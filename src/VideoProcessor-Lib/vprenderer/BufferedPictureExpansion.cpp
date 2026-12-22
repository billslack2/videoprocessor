#include <pch.h>

#include "BufferedPictureExpansion.h"

#include <algorithm>
#include <cmath>

namespace AlphaSourceCrop
{
    namespace
    {
        bool SameBounds(const ActivePictureBounds& a, const ActivePictureBounds& b)
        {
            return a.left == b.left && a.top == b.top &&
                a.right == b.right && a.bottom == b.bottom &&
                a.rasterWidth == b.rasterWidth && a.rasterHeight == b.rasterHeight &&
                a.trustedBarAxes == b.trustedBarAxes;
        }

        bool ContainsBounds(const ActivePictureBounds& outer, const ActivePictureBounds& inner)
        {
            return inner.rasterWidth == outer.rasterWidth && inner.rasterHeight == outer.rasterHeight &&
                inner.left >= outer.left && inner.top >= outer.top &&
                inner.right <= outer.right && inner.bottom <= outer.bottom &&
                inner.right > inner.left && inner.bottom > inner.top;
        }

        bool ValidVerticalBarPicture(const ActivePictureBounds& bounds)
        {
            return bounds.rasterWidth > 0 && bounds.rasterHeight > 0 &&
                bounds.left == 0 && bounds.right == bounds.rasterWidth &&
                bounds.top > 0 && bounds.bottom < bounds.rasterHeight &&
                bounds.bottom > bounds.top &&
                (bounds.top % 2) == 0 && (bounds.bottom % 2) == 0 &&
                bounds.trustedBarAxes == ActivePictureBounds::BarAxes::TOP_BOTTOM;
        }

        bool BothEdgesExpand(const ActivePictureBounds& base,
            const ActivePictureBounds& target)
        {
            return ValidVerticalBarPicture(base) && ValidVerticalBarPicture(target) &&
                base.rasterWidth == target.rasterWidth &&
                base.rasterHeight == target.rasterHeight &&
                target.top < base.top && target.bottom > base.bottom;
        }

        // A measured position can guard continuity of an already active hold,
        // but cannot acquire crop authority, prove moving picture pixels or
        // contribute a quiet endpoint sample.
        bool CurrentNativeEdgePosition(const TransitionAdmissionInput& current,
            const ActivePictureBounds& candidate, bool established)
        {
            const auto& vertical = current.evidence.axisEvidence.vertical;
            return current.evidence.available &&
                current.evidence.authorityOrigin == ActivePictureAuthorityOrigin::NATIVE &&
                current.evidence.classification == ActivePictureClassification::BAR_CROP_TRUSTED &&
                vertical.scanComplete && vertical.state == ActivePictureAxisState::TRUSTED_BARS &&
                current.retention.analysisValid && current.retention.presentationValid &&
                !current.retention.EffectiveArNearBlack() &&
                ValidVerticalBarPicture(candidate) &&
                MotionRawBoundsMatch(candidate, current.evidence, established) &&
                SameBounds(candidate, current.outwardCandidate);
        }

        // A current raw vertical-only proof retains uncertain boundary rows
        // and every source column. Once text leaves the bar, it may continue
        // an established captioned ramp without borrowing any glyph exclusion.
        bool CurrentUnmaskedGuardedNativeBars(const AnalysisLumaSource& source,
            const ActivePictureFrameIdentity& identity, const TransitionAdmissionInput& current)
        {
            const auto& evidence = current.evidence;
            const auto& candidate = evidence.trustedBounds;
            const auto& axes = evidence.axisEvidence;
            const auto& profile = evidence.verticalBarGuardProfile;
            return source.IsValid() && source.generation == identity.transportGeneration &&
                source.width == candidate.rasterWidth && source.height == candidate.rasterHeight &&
                current.sourceGeneration == identity.transportGeneration &&
                current.sourceSequence != 0 && current.sourceSequence == identity.acceptedSequence &&
                evidence.available && evidence.authorityOrigin == ActivePictureAuthorityOrigin::NATIVE &&
                evidence.classification == ActivePictureClassification::BAR_CROP_TRUSTED &&
                evidence.top.trusted && evidence.bottom.trusted &&
                ValidVerticalBarPicture(candidate) && SameBounds(candidate, current.outwardCandidate) &&
                current.retention.analysisValid && current.retention.presentationValid &&
                !current.retention.EffectiveArNearBlack() &&
                axes.HasVerifiedVerticalCropProfile(candidate) && !axes.verticalCropGlyphExclusions &&
                evidence.proposedBounds.rasterWidth == source.width &&
                evidence.proposedBounds.rasterHeight == source.height &&
                evidence.proposedBounds.top == axes.sidePictureTop &&
                evidence.proposedBounds.bottom == axes.sidePictureBottom &&
                profile.evaluated && profile.completed && profile.clean &&
                profile.apertureTop == candidate.top && profile.apertureBottom == candidate.bottom;
        }

        bool SameContext(const ActivePictureFrameIdentity& a,
            const ActivePictureFrameIdentity& b)
        {
            return a.transportGeneration == b.transportGeneration &&
                a.sourceFormatGeneration == b.sourceFormatGeneration &&
                a.analysisDomainKey == b.analysisDomainKey &&
                a.viewportGeneration == b.viewportGeneration &&
                a.rendererGeneration == b.rendererGeneration;
        }

        // An end to both mattes needs positive extent on each axis. Merely
        // failing to find a bar, or using an uncropped fallback, is insufficient.
        bool NativeFullExtent(const ActivePictureBounds& base, const ActivePictureObservation& o)
        {
            const auto& b = o.bounds;
            const auto complete = [](const ActivePictureAxisEvidence& a) {
                return a.scanComplete && !a.barCandidate &&
                    a.state == ActivePictureAxisState::FULL_EXTENT_SUPPORTED;
            };
            return ValidVerticalBarPicture(base) && o.authorityOrigin == ActivePictureAuthorityOrigin::NATIVE &&
                o.classification == ActivePictureClassification::FULL_RASTER_TRUSTED &&
                b.trustedBarAxes == ActivePictureBounds::BarAxes::NONE &&
                b.rasterWidth == base.rasterWidth && b.rasterHeight == base.rasterHeight &&
                b.left == 0 && b.top == 0 && b.right == base.rasterWidth && b.bottom == base.rasterHeight &&
                complete(o.axisEvidence.horizontal) && complete(o.axisEvidence.vertical);
        }

        bool CurrentBroadEvidence(const ActivePictureBounds& base,
            const ActivePictureObservation& observation,
            const ActivePicturePresentationRetentionEvidence& retention,
            uint64_t generation, uint64_t sequence, bool fullExtent = false)
        {
            const auto& raw = retention.activePicture;
            const bool targetProved = fullExtent ?
                (NativeFullExtent(base, observation) && raw.available &&
                 raw.authorityOrigin == ActivePictureAuthorityOrigin::NATIVE &&
                 raw.classification == ActivePictureClassification::FULL_RASTER_TRUSTED &&
                 SameBounds(raw.trustedBounds, observation.bounds) &&
                 SameBounds(raw.proposedBounds, observation.bounds) &&
                 !retention.relocatedOverlayExclusionEvaluated) :
                (observation.classification == ActivePictureClassification::BAR_CROP_TRUSTED &&
                 BothEdgesExpand(base, observation.bounds));
            if (!observation.available || observation.transitionDeferred ||
                !targetProved || observation.axisEvidence.HasFailedBar() ||
                !retention.analysisValid || !retention.presentationValid ||
                retention.EffectiveArNearBlack() || !retention.expansionStripsAvailable ||
                !SameBounds(retention.expansionBase, base) ||
                !SameBounds(retention.expansionCandidate, observation.bounds))
                return false;
            return ConfirmOutwardPictureTransition({}, base, observation.bounds,
                retention, generation, sequence).broadOpposingPicture;
        }
        bool CurrentRelativeEvidence(const ActivePictureBounds& base,
            const ActivePictureObservation& observation,
            const RelativeBarContrastEvidence& pixels, bool qualifiedAspectPair,
            uint64_t generation)
        {
            const auto& axes = observation.axisEvidence;
            const auto& horizontal = axes.horizontal;
            const bool sideAllowed = horizontal.scanComplete &&
                ((horizontal.state == ActivePictureAxisState::FULL_EXTENT_SUPPORTED && !horizontal.barCandidate) ||
                 (horizontal.FailedBar() && horizontal.reason == ActivePictureAxisReason::BAR_EDGE_REJECTED));
            return qualifiedAspectPair && pixels.evaluated && pixels.valid &&
                generation != 0 && pixels.sourceGeneration == generation &&
                SameBounds(pixels.base, base) && SameBounds(pixels.target, observation.bounds) &&
                observation.available && !observation.transitionDeferred &&
                observation.authorityOrigin == ActivePictureAuthorityOrigin::NATIVE &&
                observation.classification == ActivePictureClassification::BAR_CROP_TRUSTED &&
                BothEdgesExpand(base, observation.bounds) && sideAllowed &&
                axes.vertical.scanComplete && axes.vertical.state == ActivePictureAxisState::TRUSTED_BARS;
        }

        bool ExactNativeWindowPosition(const BufferedPictureExpansionSample& sample)
        {
            const auto& observation=sample.observation;
            const auto& raw=sample.retention.activePicture;
            return observation.available && !observation.transitionDeferred &&
                observation.authorityOrigin==ActivePictureAuthorityOrigin::NATIVE &&
                observation.classification==ActivePictureClassification::BAR_CROP_TRUSTED &&
                observation.axisEvidence.vertical.scanComplete &&
                observation.axisEvidence.vertical.state==ActivePictureAxisState::TRUSTED_BARS &&
                !observation.axisEvidence.HasFailedBar() &&
                ValidVerticalBarPicture(observation.bounds) && raw.available &&
                raw.authorityOrigin==ActivePictureAuthorityOrigin::NATIVE &&
                raw.classification==ActivePictureClassification::BAR_CROP_TRUSTED &&
                raw.axisEvidence.vertical.scanComplete &&
                raw.axisEvidence.vertical.state==ActivePictureAxisState::TRUSTED_BARS &&
                !raw.axisEvidence.HasFailedBar() && raw.top.trusted && raw.bottom.trusted &&
                SameBounds(raw.trustedBounds,observation.bounds) &&
                raw.proposedBounds.left==observation.bounds.left && raw.proposedBounds.top==observation.bounds.top &&
                raw.proposedBounds.right==observation.bounds.right && raw.proposedBounds.bottom==observation.bounds.bottom &&
                raw.proposedBounds.rasterWidth==observation.bounds.rasterWidth &&
                raw.proposedBounds.rasterHeight==observation.bounds.rasterHeight;
        }

        bool ProgressiveNativeWindow(const BufferedPictureExpansionSample* samples,
            size_t count, const ActivePictureBounds& base)
        {
            if(count<OUTWARD_PICTURE_CONFIRMATIONS_REQUIRED)return false;
            for(size_t i=0;i<count;++i)
            {
                const auto& candidate=samples[i].observation.bounds;
                if(!ExactNativeWindowPosition(samples[i]) || !BothEdgesExpand(base,candidate))return false;
                if(i==0)continue;
                const auto& prior=samples[i-1].observation.bounds;
                const int top=prior.top-candidate.top,bottom=candidate.bottom-prior.bottom;
                const int step=(std::max)(2,candidate.rasterHeight/540);
                if(top<0||bottom<0||(top==0&&bottom==0)||top>step||bottom>step)return false;
            }
            // Quantized opposing edges may advance on different samples.
            // A single moving/jittering edge alone cannot delay a clean crop.
            return samples[count-1].observation.bounds.top < samples[0].observation.bounds.top &&
                samples[count-1].observation.bounds.bottom > samples[0].observation.bounds.bottom;
        }
        bool CurrentScheduledExpansion(const BufferedPictureExpansionProof& proof,
            const ActivePictureFrameIdentity& currentIdentity,
            const TransitionAdmissionInput& current, bool modelWouldAdmit)
        {
            const auto& decision = proof.decision;
            const uint8_t required = proof.fastSnap ? 2 : OUTWARD_PICTURE_CONFIRMATIONS_REQUIRED;
            if (!proof.valid || !modelWouldAdmit || !current.compatiblePresentation ||
                !current.trustedGeometryAvailable || current.sourceGeneration == 0 ||
                current.trustedGeneration != current.sourceGeneration ||
                current.sourceGeneration != currentIdentity.transportGeneration ||
                current.sourceSequence != currentIdentity.acceptedSequence ||
                decision.proofFrameCount != required ||
                decision.association != ActivePictureDecisionAssociation::OUTWARD ||
                decision.transition.clearTransition ||
                decision.transition.authoritativeClassification != current.evidence.classification ||
                (current.evidence.classification != ActivePictureClassification::BAR_CROP_TRUSTED &&
                 (proof.fastSnap || proof.relativeContrast ||
                  current.evidence.classification != ActivePictureClassification::FULL_RASTER_TRUSTED)) ||
                decision.effectiveIdentity.acceptedSequence > UINT64_MAX - (required - 1) ||
                decision.observationIdentity.acceptedSequence != decision.effectiveIdentity.acceptedSequence + required - 1 ||
                decision.configuredLookahead > ActivePictureDecisionTimeline::MAX_LOOKAHEAD_FRAMES ||
                decision.effectiveLookahead != (std::min)(decision.configuredLookahead, decision.availableLookahead) ||
                decision.effectiveLookahead < required - 1 ||
                decision.continuityGeneration == 0 || decision.lookaheadPolicyGeneration == 0 ||
                !SameBounds(decision.transition.stableBounds, current.presentationBeforeObservation) ||
                !SameBounds(decision.transition.stableBounds, current.trustedGeometry) ||
                !SameBounds(decision.transition.bounds, current.outwardCandidate) ||
                ValidateActivePictureScheduledDecision(decision, currentIdentity,
                    current.evidence.trustedBounds, current.evidence.classification) !=
                        ActivePictureScheduledDecisionValidation::ACCEPTED)
                return false;
            return true;
        }
    }

    TransitionAdmissionInput PictureMotionTrackingInput(
        const TransitionAdmissionInput& current,
        bool classicPicturePresentationAllowed)
    {
        auto tracking = current;
        if (!classicPicturePresentationAllowed &&
            (tracking.presentation.action == VerticalBarPresentationAction::NONE ||
             tracking.presentation.action == VerticalBarPresentationAction::TRANSLATE))
        {
            // Advanced subtitle composition does not move the source picture.
            // Keep all native geometry, pixel, identity and scene evidence intact.
            tracking.presentation.action = VerticalBarPresentationAction::NONE;
            tracking.translationDriftActive = false;
            tracking.previousOutward.verticalPresentationSeen = false;
        }
        return tracking;
    }

    static MovingPictureTransitionState ObserveMovingPictureTransitionImpl(
        const MovingPictureTransitionState& previous,
        const ActivePictureFrameIdentity& identity,
        const TransitionAdmissionInput& current,
        bool independentSubtitleBars, bool retainOnly)
    {
        const auto& candidate = current.evidence.trustedBounds;
        const bool context = SameContext(previous.identity, identity) &&
            SameBounds(previous.base, current.trustedGeometry);
        // An old/relabelled capture cannot rewind the episode or contribute
        // quiet proof. Context changes are handled separately below.
        if (context && previous.identity.acceptedSequence != 0 && identity.acceptedSequence != 0 &&
            identity.acceptedSequence <= previous.identity.acceptedSequence)
            return previous;
        if (!current.compatiblePresentation || !current.trustedGeometryAvailable ||
            current.sourceGeneration == 0 || current.trustedGeneration != current.sourceGeneration ||
            current.sourceGeneration != identity.transportGeneration ||
            current.sourceSequence == 0 || current.sourceSequence != identity.acceptedSequence ||
            !SameBounds(current.presentationBeforeObservation, current.trustedGeometry) ||
            current.retention.EffectiveArNearBlack() ||
            current.presentation.action != VerticalBarPresentationAction::NONE ||
            current.translationDriftActive || current.previousOutward.verticalPresentationSeen ||
            current.evidence.classification == ActivePictureClassification::FULL_RASTER_TRUSTED)
        {
            MovingPictureTransitionState reset;
            reset.change = MovingPictureTransitionChange::OWNER_OR_CONTEXT;
            return reset;
        }
        const bool adjacent = context && previous.identity.acceptedSequence != UINT64_MAX &&
            identity.acceptedSequence == previous.identity.acceptedSequence + 1 &&
            ((identity.sourceFrameNumber == 0 && previous.identity.sourceFrameNumber == 0) ||
             (previous.identity.sourceFrameNumber != UINT64_MAX &&
              identity.sourceFrameNumber == previous.identity.sourceFrameNumber + 1)) &&
            ((identity.captureTimestamp == 0 && previous.identity.captureTimestamp == 0) ||
             identity.captureTimestamp > previous.identity.captureTimestamp);
        // A gap invalidates proof, but must not re-enable intermediate crops
        // in an already established motion episode of the same context.
        auto state = context && (adjacent || previous.active || previous.awaitingPublication)
            ? previous : MovingPictureTransitionState{};
        if (!adjacent)
        {
            state.directionalChanges = 0;
            state.quietSamples = 0;
            state.missedActiveBarSamples = 0;
            if (state.subtitleAssistedBars)
            {
                // Keep the admitted pose, but the pre-gap measured position
                // cannot supply a new adjacent return-jump certificate.
                state.last = state.anchor = state.quietAnchor = {};
            }
        }
        state.change = MovingPictureTransitionChange::NONE;
        state.onsetPending = false;
        state.base = current.trustedGeometry;
        state.identity = identity;
        state.subtitleAssistedBars = state.subtitleAssistedBars || independentSubtitleBars;
        const bool nativePosition = independentSubtitleBars || CurrentNativeEdgePosition(current, candidate, previous.active && adjacent);
        const bool priorNativePosition = adjacent &&
            previous.observedNativeSourceSequence != 0 &&
            previous.observedNativeSourceSequence == previous.identity.acceptedSequence &&
            ValidVerticalBarPicture(previous.observedNative);
        // An unknown source or sequence gap cannot bridge a stale edge location.
        state.observedNative = {};
        state.observedNativeSourceSequence = 0;
        if (previous.active && adjacent && nativePosition)
        {
            state.observedNative = candidate;
            state.observedNativeSourceSequence = identity.acceptedSequence;
        }
        const auto observation = MakeActivePictureObservation(current.evidence,
            current.sourceSequence, current.framesPerSecond);
        const bool broadCertified = SameBounds(candidate, current.outwardCandidate) &&
            CurrentBroadEvidence(state.base, observation, current.retention,
                current.sourceGeneration, current.sourceSequence);
        // Strict native distributed support may continue and settle an already
        // active ramp. It cannot start an episode or bypass the ordinary quiet
        // interval before endpoint publication.
        const bool nativeDistributedContinuation = !broadCertified && previous.active && adjacent &&
            current.evidence.available &&
            current.evidence.authorityOrigin == ActivePictureAuthorityOrigin::NATIVE &&
            current.evidence.classification == ActivePictureClassification::BAR_CROP_TRUSTED &&
            !current.evidence.axisEvidence.HasFailedBar() &&
            SameBounds(candidate, current.outwardCandidate) &&
            BothEdgesExpand(state.base, candidate) &&
            ConfirmOutwardPictureTransition({}, state.base, candidate, current.retention,
                current.sourceGeneration, current.sourceSequence).nativeDistributedPicture;
        // The caption cannot nominate an edge: this route requires two freshly
        // inspected independent physical bars on this exact source frame. It
        // certifies motion positions, not a new display crop. A FIT proof gap
        // may retain the old pose but cannot make movement or an endpoint true.
        // Once the caption leaves the bar, an independently current raw native
        // position AND existing pixel certificate can resume an active episode.
        const bool nativeContinuation = retainOnly && (state.active || state.awaitingPublication) &&
            nativePosition && (broadCertified || nativeDistributedContinuation);
        const bool certified = nativeContinuation || (!retainOnly &&
            (broadCertified || nativeDistributedContinuation ||
             (independentSubtitleBars && BothEdgesExpand(state.base, candidate))));
        // Unknown caption proof invalidates observedNative, not the last
        // certified position. A returning native cut must still end the hold;
        // allow only the travel possible over adjacent unmeasured samples.
        const int scanStep = (std::max)(2, candidate.rasterHeight / 540);
        const auto returnTravel = (std::max)(int64_t((std::max)(4, candidate.rasterHeight / 100)),
            int64_t(scanStep) * (int64_t((std::min)(previous.missedActiveBarSamples,
                static_cast<uint32_t>((std::max)(0, candidate.rasterHeight)))) + 1));
        const bool abruptAfterCaptionGap = previous.active && previous.subtitleAssistedBars &&
            adjacent && nativePosition && previous.missedActiveBarSamples != 0 &&
            ValidVerticalBarPicture(previous.last) &&
            (std::abs(previous.last.top - candidate.top) > returnTravel ||
             std::abs(previous.last.bottom - candidate.bottom) > returnTravel);
        // A trusted different crop (including a cut back to the old scope)
        // leaves this outward episode immediately, even without expansion strips.
        if (current.evidence.available &&
            current.evidence.classification == ActivePictureClassification::BAR_CROP_TRUSTED &&
            (!BothEdgesExpand(state.base, candidate) || abruptAfterCaptionGap ||
             (nativePosition && priorNativePosition &&
              (std::abs(previous.observedNative.top - candidate.top) > (std::max)(4, candidate.rasterHeight / 100) ||
               std::abs(previous.observedNative.bottom - candidate.bottom) > (std::max)(4, candidate.rasterHeight / 100)))))
        {
            const bool keepPresentationHold = state.active || state.awaitingPublication;
            const auto reason = !BothEdgesExpand(state.base, candidate)
                ? MovingPictureTransitionChange::DIFFERENT_CROP
                : MovingPictureTransitionChange::ABRUPT_NATIVE;
            state = {};
            state.change = reason;
            state.awaitingPublication = keepPresentationHold;
            state.base = current.trustedGeometry;
            state.identity = identity;
            state.subtitleAssistedBars = independentSubtitleBars;
            if (!certified) return state;
            state.anchor = state.last = state.quietAnchor = candidate;
            if (!previous.active && nativePosition)
            {
                state.observedNative = candidate;
                state.observedNativeSourceSequence = identity.acceptedSequence;
            }
            return state;
        }
        if (!certified)
        {
            // A ramp near the raster edge may lose bar authority. Keep the
            // established hold, but never count darkness/ambiguity as settled bars.
            // Fresh full authority and unrelated owners were handled above.
            state.quietSamples = 0;
            if (state.active || state.awaitingPublication)
            {
                state.directionalChanges = 0;
                if (state.active && state.subtitleAssistedBars && adjacent)
                    state.missedActiveBarSamples = static_cast<uint32_t>((std::min)(
                        uint64_t(state.missedActiveBarSamples) + 1,
                        uint64_t((std::max)(0, state.base.rasterHeight))));
                return state;
            }
            // Preserve only a short, adjacent seed gap. No missing frame adds
            // motion credit, and the next proof must rejoin the last measured
            // position at the detector's bounded step before reusing its anchor.
            if (adjacent && state.subtitleAssistedBars &&
                ValidVerticalBarPicture(state.last) && state.missingBarProofSamples < 2)
            {
                if (!previous.onsetPending && previous.missingBarProofSamples == 0)
                    state.directionalChanges = 0;
                ++state.missingBarProofSamples;
                return state;
            }
            return {};
        }
        // Keep the exact certified native predecessor for onset, never unknown pixels.
        if (nativePosition)
        {
            state.observedNative = candidate;
            state.observedNativeSourceSequence = identity.acceptedSequence;
        }
        if (!state.active && !state.awaitingPublication && state.missingBarProofSamples != 0)
        {
            const int scanStep = (std::max)(2, candidate.rasterHeight / 540);
            const int maxTravel = scanStep * static_cast<int>(state.missingBarProofSamples + 1);
            const int topTravel = state.last.top - candidate.top;
            const int bottomTravel = candidate.bottom - state.last.bottom;
            const bool boundedTravel = topTravel >= 0 && bottomTravel >= 0 &&
                topTravel <= maxTravel && bottomTravel <= maxTravel;
            if (!boundedTravel)
                state.anchor = candidate; // A cut/reversal hidden in the gap is a new seed.
            // Renew deferred publication only from fresh, opposing motion.
            // Missing frames supplied no votes. A stationary return or a
            // one-sided edge change must take the ordinary confirmation path.
            state.onsetPending = state.directionalChanges != 0 && nativePosition &&
                boundedTravel && topTravel > 0 && bottomTravel > 0;
            if (!state.onsetPending)
                state.directionalChanges = 0;
            state.last = state.quietAnchor = candidate;
            state.missingBarProofSamples = 0;
            state.quietSamples = 0;
            return state;
        }
        state.missingBarProofSamples = 0;
        state.missedActiveBarSamples = 0;
        if (!adjacent || previous.last.rasterHeight == 0)
        {
            state.anchor = state.last = state.quietAnchor = candidate;
            return state;
        }
        const int topStep = previous.last.top - candidate.top;
        const int bottomStep = candidate.bottom - previous.last.bottom;
        state.last = candidate;
        if (!state.active)
        {
            // A moving preview can otherwise publish before the longer motion
            // threshold is reached. Defer only this freshly certified small step;
            // static, unknown, abrupt, reversed or non-native samples cannot renew it.
            state.onsetPending = !state.awaitingPublication && nativePosition && adjacent &&
                previous.directionalChanges > 0 &&
                previous.observedNativeSourceSequence == previous.identity.acceptedSequence &&
                SameBounds(previous.observedNative, previous.last) &&
                candidate.top < state.quietAnchor.top && candidate.bottom > state.quietAnchor.bottom &&
                topStep >= 0 && bottomStep >= 0 && (topStep > 0 || bottomStep > 0) &&
                topStep <= scanStep && bottomStep <= scanStep;
            if (topStep < 0 || bottomStep < 0)
            {
                state.anchor = candidate;
                state.directionalChanges = 0;
            }
            else if (topStep > 0 || bottomStep > 0)
                ++state.directionalChanges;
            if (state.directionalChanges >= 3 &&
                state.anchor.top - candidate.top > 2 * scanStep &&
                candidate.bottom - state.anchor.bottom > 2 * scanStep)
            {
                state.active = true;
                state.onsetPending = false;
                state.awaitingPublication = false;
                state.change = MovingPictureTransitionChange::ACQUIRED;
                state.observedNative = nativePosition ? candidate : ActivePictureBounds{};
                state.observedNativeSourceSequence = nativePosition ? identity.acceptedSequence : 0;
                state.quietAnchor = candidate;
                state.quietSamples = 1;
            }
            return state;
        }
        // Caption-assisted native measurements can advance by one chroma pair
        // while still inside the quiet band. Count a new outward extreme as
        // motion; returning to an already observed edge is ordinary jitter.
        const bool extending = state.subtitleAssistedBars && nativePosition &&
            candidate.top <= state.quietAnchor.top && candidate.bottom >= state.quietAnchor.bottom &&
            (candidate.top < state.quietAnchor.top || candidate.bottom > state.quietAnchor.bottom) &&
            topStep >= 0 && bottomStep >= 0 && (topStep > 0 || bottomStep > 0);
        if (extending || std::abs(candidate.top - state.quietAnchor.top) > scanStep ||
            std::abs(candidate.bottom - state.quietAnchor.bottom) > scanStep)
        {
            state.quietAnchor = candidate;
            state.quietSamples = 1;
        }
        else
            ++state.quietSamples;
        const double fps = std::isfinite(current.framesPerSecond) && current.framesPerSecond > 0
            ? current.framesPerSecond : 60.0;
        const auto required = static_cast<uint32_t>((std::max)(2.0, std::ceil(fps * 0.250) + 1));
        if (state.quietSamples >= required)
        {
            state.active = false;
            state.awaitingPublication = true;
            state.change = MovingPictureTransitionChange::QUIET_ENDPOINT;
            state.quietSamples = 0;
            // A stationary endpoint must not reuse the finished ramp's motion
            // count on the next frame while local publication is confirming.
            state.directionalChanges = 0;
            state.anchor = candidate;
        }
        return state;
    }

    MovingPictureTransitionState ObserveMovingPictureTransition(
        const MovingPictureTransitionState& previous,
        const ActivePictureFrameIdentity& identity,
        const TransitionAdmissionInput& current)
    {
        return ObserveMovingPictureTransitionImpl(previous, identity, current, false, false);
    }

    MovingPictureTransitionState ObserveSubtitleAssistedMovingPictureTransition(
        const MovingPictureTransitionState& previous,
        const ActivePictureFrameIdentity& identity,
        const TransitionAdmissionInput& current,
        bool classicPicturePresentationAllowed,
        const AnalysisLumaSource& source,
        const SubtitleAssistedVerticalBarProof& subtitleBars,
        uint64_t policyGeneration, uint64_t continuityGeneration,
        SubtitleScriptHint scriptHint)
    {
        const bool independentBars = !classicPicturePresentationAllowed &&
            subtitleBars.IsCurrentFor(source, identity,
                policyGeneration, continuityGeneration, scriptHint) &&
            current.sourceGeneration == identity.transportGeneration &&
            current.sourceSequence == identity.acceptedSequence &&
            current.evidence.available &&
            current.evidence.authorityOrigin == ActivePictureAuthorityOrigin::NATIVE &&
            current.evidence.classification == ActivePictureClassification::BAR_CROP_TRUSTED &&
            current.evidence.axisEvidence.vertical.scanComplete &&
            current.evidence.axisEvidence.vertical.state == ActivePictureAxisState::TRUSTED_BARS &&
            current.retention.analysisValid && current.retention.presentationValid &&
            !current.retention.EffectiveArNearBlack() &&
            ValidVerticalBarPicture(subtitleBars.candidate) &&
            SameBounds(subtitleBars.candidate, subtitleBars.evidence.trustedBounds) &&
            SameBounds(subtitleBars.candidate, current.evidence.trustedBounds) &&
            SameBounds(subtitleBars.candidate, current.outwardCandidate) &&
            SameBounds(subtitleBars.evidence.proposedBounds, current.evidence.proposedBounds);
        auto prior = previous;
        if (prior.subtitleAssistedBars)
        {
            if (prior.subtitleBarPolicyGeneration != policyGeneration ||
                prior.subtitleBarScriptHint != scriptHint)
                prior = {};
            else if (prior.subtitleBarContinuityGeneration != continuityGeneration)
            {
                // Queue retirement also breaks analysis continuity. Preserve
                // only an established same-context pose, never its old proof.
                if ((prior.active || prior.awaitingPublication) &&
                    SameContext(prior.identity, identity) &&
                    SameBounds(prior.base, current.trustedGeometry))
                {
                    prior.anchor = prior.last = prior.quietAnchor = prior.observedNative = {};
                    prior.observedNativeSourceSequence = 0;
                    prior.directionalChanges = prior.quietSamples = 0;
                    prior.missingBarProofSamples = prior.missedActiveBarSamples = 0;
                    prior.subtitleBarContinuityGeneration = continuityGeneration;
                }
                else
                    prior = {};
            }
        }
        const bool guardedNativeContinuation = !classicPicturePresentationAllowed &&
            prior.subtitleAssistedBars && (prior.active || prior.awaitingPublication) &&
            SameContext(prior.identity, identity) && SameBounds(prior.base, current.trustedGeometry) &&
            CurrentUnmaskedGuardedNativeBars(source, identity, current);
        auto tracking = PictureMotionTrackingInput(current, classicPicturePresentationAllowed);
        bool retainOnly = false;
        if (!classicPicturePresentationAllowed &&
            tracking.presentation.action == VerticalBarPresentationAction::FIT)
        {
            const bool sameEpisode = prior.subtitleAssistedBars &&
                (prior.active || prior.awaitingPublication ||
                 (ValidVerticalBarPicture(prior.last) && prior.missingBarProofSamples < 2)) &&
                SameContext(prior.identity, identity) &&
                SameBounds(prior.base, current.trustedGeometry);
            if (independentBars || sameEpisode)
            {
                tracking.presentation.action = VerticalBarPresentationAction::NONE;
                tracking.translationDriftActive = false;
                tracking.previousOutward.verticalPresentationSeen = false;
                retainOnly = !independentBars && !guardedNativeContinuation;
            }
        }
        auto result = ObserveMovingPictureTransitionImpl(prior, identity, tracking,
            independentBars || guardedNativeContinuation, retainOnly);
        if (result.subtitleAssistedBars)
        {
            result.subtitleBarPolicyGeneration = policyGeneration;
            result.subtitleBarContinuityGeneration = continuityGeneration;
            result.subtitleBarScriptHint = scriptHint;
        }
        return result;
    }

    bool TryWithdrawMovingMatte(const MovingPictureTransitionState& previous,
        const MovingPictureTransitionState& current, const TransitionAdmissionInput& input,
        bool sourceInterrupted, TransitionAdmissionDecision& admission)
    {
        const auto& evidence = input.evidence;
        if (sourceInterrupted || !previous.active || !current.active ||
            !admission.observation.available || !evidence.available || !evidence.structuredVerticalExtent ||
            evidence.classification != ActivePictureClassification::PROVISIONAL ||
            evidence.authorityOrigin != ActivePictureAuthorityOrigin::NATIVE ||
            input.retention.EffectiveArNearBlack() || !admission.observation.transitionDeferred ||
            admission.observation.frameNumber != input.sourceSequence)
            return false;
        const auto& id = input.sourceIdentity;
        const auto& prior = previous.identity;
        if (!SameContext(prior, id) || !SameAnalysisFrameIdentity(current.identity, id) ||
            !id.transportGeneration || id.transportGeneration != input.sourceGeneration ||
            input.trustedGeneration != input.sourceGeneration || !input.trustedGeometryAvailable ||
            !input.compatiblePresentation ||
            !id.acceptedSequence || id.acceptedSequence != input.sourceSequence ||
            id.acceptedSequence != prior.acceptedSequence + 1 ||
            !id.sourceFrameNumber || id.sourceFrameNumber != prior.sourceFrameNumber + 1 ||
            id.captureTimestamp <= prior.captureTimestamp)
            return false;

        // A gap may retain the presentation, but cannot prove travel. Require
        // the established pair and its last measured position near both edges.
        const auto& base = current.base;
        const auto& last = previous.last;
        const auto& raw = evidence.proposedBounds;
        const int w = base.rasterWidth, h = base.rasterHeight;
        const int nearEdge = (std::max)(4, h / 100);
        if (!SameBounds(base, previous.base) ||
            !SameBounds(base, input.presentationBeforeObservation) ||
            !SameBounds(base, input.trustedGeometry) ||
            base.trustedBarAxes != ActivePictureBounds::BarAxes::TOP_BOTTOM ||
            base.left != 0 || base.right != w ||
            // ContinuousOuterRows verifies up to a quarter-raster per edge.
            base.top > h/4 || h-base.bottom > h/4 ||
            !ValidVerticalBarPicture(last) ||
            last.rasterWidth != w || last.rasterHeight != h ||
            last.top <= 0 || last.top > nearEdge || last.top >= base.top ||
            last.bottom >= h || h-last.bottom > nearEdge || last.bottom <= base.bottom ||
            raw.rasterWidth != w || raw.rasterHeight != h || raw.top != 0 || raw.bottom != h ||
            raw.left < 0 || raw.left > 2 || raw.right < w-2 || raw.right > w)
            return false;
        // Keep the observation provisional and deferred. Only the native
        // transition model can withdraw this exact base, subject to its 5% rule.
        admission.observation.disprovedMatteSequence = input.sourceSequence;
        admission.observation.disprovedMatteBase = base;
        return true;
    }

    void CompleteMovingPictureTransition(MovingPictureTransitionState& state,
        const TransitionAdmissionInput& current,
        const ActivePictureTransitionDecision& transition)
    {
        if (!state.awaitingPublication || state.active ||
            !HasCurrentMovingPictureTransition(state, current.sourceGeneration, current.sourceSequence))
            return;
        // Publication has already passed normal live/queued admission. The
        // model may also deliberately retain a pixel-safe crop within its
        // deadband; do not wait forever for a publication it need not produce.
        const bool retainedCrop = current.evidence.available &&
            current.evidence.classification == ActivePictureClassification::BAR_CROP_TRUSTED &&
            current.retention.analysisValid && current.retention.presentationValid &&
            !current.retention.EffectiveArNearBlack() && current.retention.excludedBandsPixelSafe &&
            SameBounds(state.base, current.trustedGeometry) &&
            (ContainsBounds(current.trustedGeometry, current.evidence.trustedBounds) ||
             IsPixelSafeCropReaffirmation(current.trustedGeometry, current.evidence.trustedBounds, true));
        if ((transition.publish && transition.stable && !transition.clearTransition) || retainedCrop)
            state = {};
    }

    bool HasCurrentMovingPictureTransition(const MovingPictureTransitionState& state,
        uint64_t sourceGeneration, uint64_t sourceSequence)
    {
        return (state.active || state.awaitingPublication) && sourceGeneration != 0 && sourceSequence != 0 &&
            state.identity.transportGeneration == sourceGeneration &&
            state.identity.acceptedSequence == sourceSequence;
    }

    bool HasCurrentMovingPictureOnset(const MovingPictureTransitionState& state,
        uint64_t sourceGeneration, uint64_t sourceSequence)
    {
        return state.onsetPending && !state.active && !state.awaitingPublication &&
            sourceGeneration != 0 && sourceSequence != 0 &&
            state.identity.transportGeneration == sourceGeneration &&
            state.identity.acceptedSequence == sourceSequence;
    }
    void ConstrainMovingPictureTransition(const MovingPictureTransitionState& state,
        TransitionAdmissionDecision& admission)
    {
        if (!state.active && !HasCurrentMovingPictureOnset(state,
            state.identity.transportGeneration, admission.observation.frameNumber)) return;
        admission.deferOutward = true;
        admission.observation.transitionDeferred = true;
        admission.observation.classification = ActivePictureClassification::PROVISIONAL;
    }

    BufferedPictureExpansionProof BuildBufferedPictureExpansion(
        const BufferedPictureExpansionSample* samples, size_t count,
        const ActivePictureBounds& base, uint8_t configuredLookahead,
        uint8_t availableLookahead, uint64_t continuityGeneration,
        uint64_t policyGeneration, BufferedPictureExpansionDiagnostic* diagnostic)
    {
        BufferedPictureExpansionProof proof;
        BufferedPictureExpansionDiagnostic details;
        auto rejected = [&](const char* reason, int sample = -1)
        {
            details.reason = reason;
            details.failedSample = sample;
            if (diagnostic) *diagnostic = details;
            return proof;
        };
        constexpr uint8_t required = OUTWARD_PICTURE_CONFIRMATIONS_REQUIRED;
        constexpr uint8_t lead = required - 1;
        if (!samples || count < required || configuredLookahead < lead ||
            availableLookahead < lead || continuityGeneration == 0 || policyGeneration == 0)
            return rejected("budget");
        const auto& first = samples[0];
        if (first.identity.transportGeneration == 0 ||
            first.identity.sourceFormatGeneration == 0 || first.identity.acceptedSequence == 0 ||
            first.identity.acceptedSequence > UINT64_MAX - lead)
            return rejected("first-identity");

        const bool fullExtent = first.observation.classification == ActivePictureClassification::FULL_RASTER_TRUSTED;
        bool relativeReady = !fullExtent;
        for (uint8_t i = 0; i < required; ++i)
        {
            const auto& sample = samples[i];
            relativeReady = relativeReady && sample.nearBlackEvaluated &&
                !sample.retention.EffectiveArNearBlack() && sample.retention.analysisValid && sample.retention.presentationValid &&
                sample.retention.expansionStripsAvailable &&
                SameBounds(first.observation.bounds, sample.observation.bounds) &&
                CurrentRelativeEvidence(base, sample.observation, sample.relativeContrast,
                    sample.qualifiedAspectPair, first.identity.transportGeneration);
        }
        OutwardPictureConfirmationState confirmation;
        for (uint8_t i = 0; i < required; ++i)
        {
            const auto& sample = samples[i];
            if (!SameContext(first.identity, sample.identity) ||
                sample.identity.acceptedSequence != first.identity.acceptedSequence + i ||
                sample.observation.frameNumber != sample.identity.acceptedSequence)
                return rejected("sample-identity", i);
            if (!relativeReady && (!sample.nearBlackEvaluated ||
                !CurrentBroadEvidence(base, sample.observation, sample.retention,
                    first.identity.transportGeneration, sample.identity.acceptedSequence, fullExtent)))
                return rejected("sample-evidence", i);
            // Accepted sequence continuity is mandatory. Where capture metadata
            // is supplied, repeated or missing source frames cannot count.
            if (i != 0 &&
                ((sample.identity.sourceFrameNumber != 0 || samples[i - 1].identity.sourceFrameNumber != 0) &&
                    (samples[i - 1].identity.sourceFrameNumber == UINT64_MAX ||
                     sample.identity.sourceFrameNumber != samples[i - 1].identity.sourceFrameNumber + 1)))
                return rejected("source-continuity", i);
            if (i != 0 &&
                ((sample.identity.captureTimestamp != 0 || samples[i - 1].identity.captureTimestamp != 0) &&
                    sample.identity.captureTimestamp <= samples[i - 1].identity.captureTimestamp))
                return rejected("timestamp-continuity", i);
            if (!relativeReady)
            {
                const auto result = ConfirmOutwardPictureTransition(confirmation, base,
                    sample.observation.bounds, sample.retention,
                    first.identity.transportGeneration, sample.identity.acceptedSequence);
                confirmation = result.state;
                // A restart means geometry wandered beyond the anchored scan step.
                if (!result.broadOpposingPicture || confirmation.confirmations != i + 1)
                    return rejected("geometry-continuity", i);
            }
        }

        details.passes = true;
        details.reason = relativeReady ? "relative-proof-ready" : "proof-ready";
        if (diagnostic) *diagnostic = details;
        proof.valid = true;
        proof.relativeContrast = relativeReady;
        proof.progressiveNativeEdges = !relativeReady && ProgressiveNativeWindow(samples, required, base);
        auto& decision = proof.decision;
        decision.observationIdentity = samples[required - 1].identity;
        decision.effectiveIdentity = first.identity;
        decision.configuredLookahead = (std::min)(configuredLookahead,
            ActivePictureDecisionTimeline::MAX_LOOKAHEAD_FRAMES);
        decision.availableLookahead = availableLookahead;
        decision.effectiveLookahead = (std::min)(decision.configuredLookahead, availableLookahead);
        decision.proofFrameCount = required;
        decision.continuityGeneration = continuityGeneration;
        decision.lookaheadPolicyGeneration = policyGeneration;
        decision.association = ActivePictureDecisionAssociation::OUTWARD;
        auto& transition = decision.transition;
        transition.state = ActivePictureTransitionState::STABLE;
        transition.bounds = first.observation.bounds;
        transition.stableBounds = base;
        transition.publish = true;
        transition.stable = true;
        transition.diagnostic = true;
        transition.clearTransition = false;
        transition.authoritativeClassification = first.observation.classification;
        transition.matchingCandidates = required;
        transition.contradictoryCandidates = required;
        transition.confidence = 1.0;
        transition.firstContradictoryFrame = first.observation.frameNumber;
        transition.decisionLatencyFrames = lead;
        transition.reason = fullExtent ? "buffered native full extent and both expanding strips confirmed" :
            relativeReady ? "buffered known-aspect relative bar contrast confirmed on current and future frames" :
            "buffered broad picture expansion confirmed on current and future frames";
        return proof;
    }

    // Opt-in only: two distinct current/future native observations prove a
    // snapped scope-to-in-picture expansion. Nothing is retained after the
    // existing model commits, and this path never waits for optional work.
    BufferedPictureExpansionProof BuildBufferedFastSnap(
        const BufferedPictureExpansionSample* samples, size_t count,
        const ActivePictureBounds& base, uint8_t configuredLookahead,
        uint8_t availableLookahead, uint64_t continuityGeneration,
        uint64_t policyGeneration, double maximumAspect)
    {
        BufferedPictureExpansionProof proof;
        if (!samples || count < 2 || configuredLookahead < 1 || availableLookahead < 1 ||
            !continuityGeneration || !policyGeneration || !std::isfinite(maximumAspect) ||
            maximumAspect < 1.0 || maximumAspect > 4.0) return proof;
        const auto& first=samples[0];const auto& b=first.observation.bounds;
        if (!first.identity.transportGeneration || !first.identity.sourceFormatGeneration ||
            !first.identity.acceptedSequence || first.identity.acceptedSequence==UINT64_MAX ||
            !ValidVerticalBarPicture(base) || !ValidVerticalBarPicture(b) ||
            base.rasterWidth!=b.rasterWidth || base.rasterHeight!=b.rasterHeight ||
            base.left!=0 || b.left!=0 || base.right!=base.rasterWidth || b.right!=b.rasterWidth ||
            double(base.right-base.left)/double(base.bottom-base.top)<=maximumAspect ||
            double(b.right-b.left)/double(b.bottom-b.top)>maximumAspect ||
            base.top-b.top<=(std::max)(4,b.rasterHeight/100) ||
            b.bottom-base.bottom<=(std::max)(4,b.rasterHeight/100)) return proof;
        for (size_t i=0;i<2;++i) {
            const auto& sample=samples[i];const auto& observation=sample.observation;
            if (!SameContext(first.identity,sample.identity) ||
                sample.identity.acceptedSequence!=first.identity.acceptedSequence+i ||
                observation.frameNumber!=sample.identity.acceptedSequence ||
                !SameBounds(observation.bounds,b) || !sample.nearBlackEvaluated ||
                !observation.available || observation.transitionDeferred ||
                observation.authorityOrigin!=ActivePictureAuthorityOrigin::NATIVE ||
                observation.classification!=ActivePictureClassification::BAR_CROP_TRUSTED ||
                sample.retention.EffectiveArNearBlack()) return proof;
            if (i && ((samples[0].identity.sourceFrameNumber || sample.identity.sourceFrameNumber) &&
                (samples[0].identity.sourceFrameNumber==UINT64_MAX ||
                 sample.identity.sourceFrameNumber!=samples[0].identity.sourceFrameNumber+1))) return proof;
            if (i && ((samples[0].identity.captureTimestamp || sample.identity.captureTimestamp) &&
                sample.identity.captureTimestamp<=samples[0].identity.captureTimestamp)) return proof;
            const auto evidence=ConfirmOutwardPictureTransition({},base,b,sample.retention,
                first.identity.transportGeneration,sample.identity.acceptedSequence);
            if (!evidence.broadOpposingPicture && !evidence.nativeDistributedPicture) return proof;
        }
        proof.valid=true;proof.fastSnap=true;
        auto& d=proof.decision;d.observationIdentity=samples[1].identity;d.effectiveIdentity=first.identity;
        d.configuredLookahead=(std::min)(configuredLookahead,ActivePictureDecisionTimeline::MAX_LOOKAHEAD_FRAMES);
        d.availableLookahead=availableLookahead;d.effectiveLookahead=(std::min)(d.configuredLookahead,availableLookahead);
        d.proofFrameCount=2;d.continuityGeneration=continuityGeneration;d.lookaheadPolicyGeneration=policyGeneration;
        d.association=ActivePictureDecisionAssociation::OUTWARD;
        auto& t=d.transition;t.state=ActivePictureTransitionState::STABLE;t.bounds=b;t.stableBounds=base;
        t.publish=t.stable=t.diagnostic=true;t.clearTransition=false;
        t.authoritativeClassification=ActivePictureClassification::BAR_CROP_TRUSTED;
        t.matchingCandidates=t.contradictoryCandidates=2;t.confidence=1.0;
        t.firstContradictoryFrame=first.observation.frameNumber;t.decisionLatencyFrames=1;
        t.reason="two-frame native snapped outward picture confirmed";return proof;
    }
    bool ValidateBufferedFastSnap(const BufferedPictureExpansionProof& proof,
        const ActivePictureFrameIdentity& currentIdentity,
        const TransitionAdmissionInput& current,bool modelWouldAdmit,double maximumAspect)
    {
        if (!proof.fastSnap || proof.relativeContrast || !std::isfinite(maximumAspect) ||
            maximumAspect<1.0 || maximumAspect>4.0 ||
            !CurrentScheduledExpansion(proof,currentIdentity,current,modelWouldAdmit)) return false;
        const auto& b=current.evidence.trustedBounds;const auto& base=current.trustedGeometry;
        if (!ValidVerticalBarPicture(b) || !ValidVerticalBarPicture(base) ||
            double(b.right-b.left)/double(b.bottom-b.top)>maximumAspect ||
            double(base.right-base.left)/double(base.bottom-base.top)<=maximumAspect ||
            EvaluateTransitionAdmission(current).deferPartialComposition) return false;
        const auto evidence=ConfirmOutwardPictureTransition({},current.trustedGeometry,b,current.retention,
            current.sourceGeneration,current.sourceSequence);
        return evidence.broadOpposingPicture || evidence.nativeDistributedPicture;
    }

    BufferedPictureExpansionDiagnostic InspectBufferedPictureExpansion(
        const BufferedPictureExpansionSample* samples, size_t count,
        const ActivePictureBounds& base, uint8_t configuredLookahead,
        uint8_t availableLookahead, uint64_t continuityGeneration,
        uint64_t policyGeneration)
    {
        BufferedPictureExpansionDiagnostic diagnostic;
        // Evaluate the exact production certificate, then discard it locally.
        // The caller receives metrics, never a certificate it can publish.
        BuildBufferedPictureExpansion(samples, count, base, configuredLookahead,
            availableLookahead, continuityGeneration, policyGeneration, &diagnostic);
        return diagnostic;
    }

    bool ObserveBufferedExpansionShadow(BufferedExpansionShadowTrace& trace,
        const ActivePictureFrameIdentity& identity, const ActivePictureBounds& base,
        bool passes, uint64_t policyGeneration, uint64_t continuityGeneration)
    {
        if (!trace.active || !SameContext(trace.identity, identity) ||
            !SameBounds(trace.base, base) || trace.policyGeneration != policyGeneration ||
            trace.continuityGeneration != continuityGeneration ||
            identity.acceptedSequence < trace.identity.acceptedSequence)
        {
            trace = {};
            trace.active = true;
            trace.base = base;
            trace.policyGeneration = policyGeneration;
            trace.continuityGeneration = continuityGeneration;
            trace.firstSequence = identity.acceptedSequence;
        }
        else if (identity.acceptedSequence == trace.identity.acceptedSequence)
            return false;
        trace.identity = identity;
        ++trace.windows;
        if (!passes) return false;
        ++trace.passes;
        if (trace.firstPassSequence != 0) return false;
        trace.firstPassSequence = identity.acceptedSequence;
        return true;
    }

    BufferedPictureExpansionSample MakeBufferedPictureSample(
        const ActivePictureFrameIdentity& identity, const ActivePictureEvidence& evidence,
        double framesPerSecond, bool nearBlackEvaluated, bool globalNearBlack)
    {
        BufferedPictureExpansionSample sample;
        sample.identity = identity;
        sample.observation = MakeActivePictureObservation(evidence,
            identity.acceptedSequence, framesPerSecond);
        sample.nearBlackEvaluated = nearBlackEvaluated;
        sample.retention.globalNearBlack = globalNearBlack;
        return sample;
    }

    bool BufferedPictureReferenceMatches(const ActivePictureFrameIdentity& first,
        uint64_t trustedSourceGeneration, uint64_t trustedSourceFormat,
        uint64_t liveViewportGeneration)
    {
        return trustedSourceGeneration != 0 && trustedSourceFormat != 0 &&
            first.acceptedSequence != 0 &&
            first.transportGeneration == trustedSourceGeneration &&
            first.rendererGeneration == trustedSourceGeneration &&
            first.sourceFormatGeneration == trustedSourceFormat &&
            first.viewportGeneration == liveViewportGeneration;
    }

    bool GuardedRememberedReferenceMatches(const ActivePictureFrameIdentity& first,
        uint64_t trustedSourceGeneration, uint64_t trustedSourceFormat,
        uint64_t liveViewportGeneration, uint64_t capturedShaderGeneration,
        uint64_t currentShaderGeneration)
    {
        return BufferedPictureReferenceMatches(first, trustedSourceGeneration,
            trustedSourceFormat, liveViewportGeneration) &&
            capturedShaderGeneration != 0 &&
            // Shader lifetimes and queue/source lifetimes are independent counters.
            capturedShaderGeneration == currentShaderGeneration;
    }
    ActivePictureFrameDecision BuildBufferedInwardDecision(
        const BufferedPictureExpansionSample* samples, size_t count,
        ActivePictureTransitionModel liveModel, const ActivePictureBounds& base,
        uint8_t configuredLookahead, uint8_t availableLookahead,
        uint64_t continuityGeneration, uint64_t policyGeneration)
    {
        ActivePictureFrameDecision result;
        const uint8_t budget = (std::min)((std::min)(configuredLookahead,
            ActivePictureDecisionTimeline::MAX_LOOKAHEAD_FRAMES), availableLookahead);
        if (!samples || count < 2 || budget == 0 ||
            continuityGeneration == 0 || policyGeneration == 0) return result;
        const auto& first = samples[0];
        ActivePictureTransitionDecision geometry;
        geometry.stableBounds = base;
        geometry.bounds = first.observation.bounds;
        if (!IsExactInwardActivePictureAssociationGeometry(geometry,
                first.observation.classification) ||
            first.identity.transportGeneration == 0 ||
            first.identity.sourceFormatGeneration == 0 || first.identity.acceptedSequence == 0 ||
            first.identity.acceptedSequence > UINT64_MAX - budget) return result;
        // A cut may invalidate pre-window candidates before the live consumer.
        // Retain established geometry/deadbands, but prove this window afresh.
        liveModel.ResetCandidateEvidence();
        count = (std::min)(count, size_t(budget) + 1);
        for (size_t i = 0; i < count; ++i)
        {
            const auto& sample = samples[i];
            if (!SameContext(first.identity, sample.identity) ||
                sample.identity.acceptedSequence != first.identity.acceptedSequence + i ||
                sample.observation.frameNumber != sample.identity.acceptedSequence ||
                !sample.observation.available || sample.observation.transitionDeferred ||
                sample.observation.classification != ActivePictureClassification::BAR_CROP_TRUSTED ||
                sample.observation.axisEvidence.HasBlockingFailedBar(sample.observation.bounds) ||
                !SameBounds(first.observation.bounds, sample.observation.bounds) ||
                !sample.nearBlackEvaluated || sample.retention.EffectiveArNearBlack())
                return {};
            if (i != 0 &&
                ((sample.identity.sourceFrameNumber != 0 || samples[i-1].identity.sourceFrameNumber != 0) &&
                 (samples[i-1].identity.sourceFrameNumber == UINT64_MAX ||
                  sample.identity.sourceFrameNumber != samples[i-1].identity.sourceFrameNumber + 1))) return {};
            if (i != 0 &&
                ((sample.identity.captureTimestamp != 0 || samples[i-1].identity.captureTimestamp != 0) &&
                 sample.identity.captureTimestamp <= samples[i-1].identity.captureTimestamp)) return {};
            // Established live crops are inspected on every source frame.
            // Match that cadence using already-buffered evidence, not the
            // sparse acquisition cadence used when no crop is established.
            const auto transition = liveModel.Observe(sample.observation);
            if (!transition.publish) continue;
            if (i == 0 || !SameBounds(transition.stableBounds, base) ||
                !SameBounds(transition.bounds, first.observation.bounds) ||
                !IsExactInwardActivePictureAssociationGeometry(transition,
                    sample.observation.classification)) return {};
            result.transition = transition;
            result.effectiveIdentity = first.identity;
            result.observationIdentity = sample.identity;
            result.configuredLookahead = (std::min)(configuredLookahead,
                ActivePictureDecisionTimeline::MAX_LOOKAHEAD_FRAMES);
            result.availableLookahead = availableLookahead;
            result.effectiveLookahead = budget;
            result.proofFrameCount = static_cast<uint8_t>(i + 1);
            result.continuityGeneration = continuityGeneration;
            result.lookaheadPolicyGeneration = policyGeneration;
            result.association = ActivePictureDecisionAssociation::EXACT_INWARD;
            result.inwardProof = ActivePictureInwardProofValidation::ACCEPTED;
            return result;
        }
        return result;
    }

    bool ValidateBufferedPictureExpansion(
        const BufferedPictureExpansionProof& proof,
        const ActivePictureFrameIdentity& currentIdentity,
        const TransitionAdmissionInput& current,
        bool modelWouldAdmit)
    {
        const auto& decision = proof.decision;
        if (proof.fastSnap || proof.relativeContrast ||
            !CurrentScheduledExpansion(proof, currentIdentity, current, modelWouldAdmit) ||
            current.presentation.action != VerticalBarPresentationAction::NONE ||
            current.translationDriftActive || current.previousOutward.verticalPresentationSeen)
            return false;
        const auto observation = MakeActivePictureObservation(current.evidence,
            current.sourceSequence, current.framesPerSecond);
        if (!CurrentBroadEvidence(decision.transition.stableBounds, observation,
            current.retention, current.sourceGeneration, current.sourceSequence,
            decision.transition.authoritativeClassification == ActivePictureClassification::FULL_RASTER_TRUSTED))
            return false;
        // Preserve the composition veto. Only temporal outward deferral is
        // satisfied by this independent complete proof.
        return !EvaluateTransitionAdmission(current).deferPartialComposition;
    }
    bool ConstrainBufferedMovingPictureOnset(
        const BufferedPictureExpansionProof& proof,
        const ActivePictureFrameIdentity& currentIdentity,
        const TransitionAdmissionInput& current,
        TransitionAdmissionDecision& admission)
    {
        // Geometry eligibility is deliberately not authority here: even a history
        // return must wait while this exact source window independently moves.
        if(!proof.progressiveNativeEdges || proof.relativeContrast ||
            !CurrentScheduledExpansion(proof,currentIdentity,current,true) ||
            admission.observation.frameNumber!=currentIdentity.acceptedSequence ||
            !SameBounds(admission.observation.bounds,current.evidence.trustedBounds))
            return false;
        BufferedPictureExpansionSample sample;
        sample.observation=MakeActivePictureObservation(current.evidence,current.sourceSequence,current.framesPerSecond);
        sample.retention=current.retention;
        if(!ExactNativeWindowPosition(sample) ||
            !CurrentBroadEvidence(current.trustedGeometry,sample.observation,current.retention,
                current.sourceGeneration,current.sourceSequence) ||
            EvaluateTransitionAdmission(current).deferPartialComposition)
            return false;
        admission.deferOutward=true;
        admission.observation.transitionDeferred=true;
        admission.observation.classification=ActivePictureClassification::PROVISIONAL;
        return true;
    }
    bool ValidateBufferedTranslatedPictureExpansion(
        const BufferedPictureExpansionProof& proof,
        const ActivePictureFrameIdentity& currentIdentity,
        const TransitionAdmissionInput& current, bool modelWouldAdmit,
        const ActivePictureBounds& subtitleBase)
    {
        if (proof.decision.transition.authoritativeClassification != ActivePictureClassification::BAR_CROP_TRUSTED ||
            current.presentation.action != VerticalBarPresentationAction::TRANSLATE ||
            current.sourceGeneration == 0 ||
            current.presentationEvidenceGeneration != current.sourceGeneration ||
            !SameBounds(subtitleBase, current.trustedGeometry))
            return false;
        // The complete broad-picture certificate replaces only the old owner
        // veto. All pixel, identity, composition and model gates remain intact.
        auto unowned = current;
        unowned.presentation.action = VerticalBarPresentationAction::NONE;
        unowned.translationDriftActive = false;
        unowned.previousOutward.verticalPresentationSeen = false;
        return ValidateBufferedPictureExpansion(proof, currentIdentity, unowned,
            modelWouldAdmit);
    }

    bool ValidateBufferedRelativePictureExpansion(
        const BufferedPictureExpansionProof& proof,
        const ActivePictureFrameIdentity& currentIdentity,
        const TransitionAdmissionInput& current, bool modelWouldAdmit,
        bool qualifiedAspectPair, const RelativeBarContrastEvidence& currentRelative,
        const ActivePictureBounds& subtitleBase, uint32_t fitConfirmations)
    {
        if (!proof.relativeContrast ||
            !CurrentScheduledExpansion(proof, currentIdentity, current, modelWouldAdmit) ||
            current.translationDriftActive || !current.retention.analysisValid ||
            !current.retention.presentationValid || !current.retention.expansionStripsAvailable ||
            current.retention.EffectiveArNearBlack())
            return false;
        if (current.presentation.action == VerticalBarPresentationAction::FIT)
        {
            if (fitConfirmations < VERTICAL_FIT_CONFIRMATIONS_REQUIRED ||
                current.presentationEvidenceGeneration != current.sourceGeneration ||
                !SameBounds(subtitleBase, current.trustedGeometry)) return false;
        }
        else if (current.presentation.action != VerticalBarPresentationAction::NONE ||
            current.previousOutward.verticalPresentationSeen) return false;
        const auto observation = MakeActivePictureObservation(current.evidence,
            current.sourceSequence, current.framesPerSecond);
        if (!CurrentRelativeEvidence(current.trustedGeometry, observation, currentRelative,
            qualifiedAspectPair, current.sourceGeneration)) return false;
        // Fresh samples span the full depth of both discarded bars. Retirement
        // of the FIT owner belongs to the caller, only after successful adoption.
        return !EvaluateTransitionAdmission(current).deferPartialComposition;
    }

    void RetireVerticalPresentationForBufferedExpansion(bool adopted,
        VerticalBarPresentationState& presentation, VerticalTranslationDrift& drift,
        OutwardPictureConfirmationState& outward)
    {
        if (!adopted) return;
        presentation = {};
        drift.Reset();
        outward = {};
    }

}
