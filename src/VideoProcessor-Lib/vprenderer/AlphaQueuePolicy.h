#pragma once

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>
#include <vector>

namespace AlphaQueuePolicy
{
	constexpr size_t DEFAULT_DESIRED_DEPTH = 4;
	constexpr double DEFAULT_FRAME_RATE_HZ = 60.0;
	constexpr double MINIMUM_RENDER_STALL_MS = 50.0;
	constexpr double MINIMUM_STALE_BACKLOG_AGE_MS = 100.0;

    // Render-loop local. A successful scene repeat consumes one slot without
    // advancing the source. Only that single surplus may use ready analysis.
    struct RepeatPreview
    {
        uint64_t generation = 0, nextSource = 0, format = 0, revision = 0;
        size_t target = 0;

        bool Accept(uint64_t currentGeneration, uint64_t source, uint64_t currentFormat,
            uint64_t currentRevision, size_t reserve, size_t queued, bool steady)
        {
            if (!nextSource) return false;
            if (!steady || generation != currentGeneration || source != nextSource ||
                format != currentFormat || revision != currentRevision || reserve != target ||
                queued != reserve + 2) {
                *this = {};
                return false;
            }
            ++nextSource;
            return true;
        }
    };

	struct ActivePicturePreviewWindow
	{
		size_t availableFutureFrames = 0;
		size_t effectiveFutureFrames = 0;
		std::vector<size_t> indices;
	};

	// Snapshot selection only: never changes queue depth or waits for evidence.
	// Each queue entry exposes cadenceRepeat; repeats cannot add proof votes.
	template<typename Queue>
	ActivePicturePreviewWindow SelectActivePicturePreview(const Queue& queue,
		size_t configured, size_t maxLookahead)
	{
		ActivePicturePreviewWindow result;
		if (queue.empty()) return result;
		const size_t requested = (std::min)(configured, maxLookahead);
		const bool inspect = requested > 0 && !queue.front().cadenceRepeat;
		for (size_t index = 0; index < queue.size(); ++index)
		{
			if (queue[index].cadenceRepeat) continue;
			// Count the complete buffered source window even when work is capped
			// or disabled. The current queue entry is not a future frame.
			if (index != 0) ++result.availableFutureFrames;
			if (inspect && result.indices.size() <= requested)
				result.indices.push_back(index);
		}
		result.effectiveFutureFrames = result.indices.empty() ? 0 : result.indices.size() - 1;
		return result;
	}

    // Reconstruction normally shares the AR preview. When that preview is
    // disabled, use only sources already present at normal dequeue eligibility.
    // At paired cadence +2 is the next independent scan; +3 lets the worker
    // start it a frame early. This window never participates in AR admission.
    constexpr size_t ReconstructionWindowSize = 4;
    template<typename Queue, typename Visit>
    void VisitReconstructionWindow(const Queue& queue, size_t configuredLookahead,
        Visit visit)
    {
        if (configuredLookahead || queue.empty() || queue.front().cadenceRepeat)
            return;
        size_t count = 0;
        for (const auto& entry : queue) {
            if (entry.cadenceRepeat) continue;
            visit(entry);
            if (++count == ReconstructionWindowSize) break;
        }
    }

	// Preparation may cover the independent next-source outward certificate even
	// when the configured AR admission horizon is shorter or disabled. This is
	// only a union of already buffered entries: no extra queue wait or proof vote.
	template<typename Queue>
	std::vector<size_t> SelectActivePicturePreparation(const Queue& queue,
		size_t configured, size_t maxLookahead, size_t requiredOutwardFutureFrames)
	{
		auto indices = SelectActivePicturePreview(queue, configured, maxLookahead).indices;
		size_t outwardFrames = 0;
		for (size_t index = 1; index < queue.size() &&
			outwardFrames < requiredOutwardFutureFrames; ++index)
		{
			if (queue[index].cadenceRepeat) continue;
			indices.push_back(index);
			++outwardFrames;
		}
		std::sort(indices.begin(), indices.end());
		indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
		return indices;
	}

	inline size_t NormalizeDesiredDepth(size_t value)
	{
		return std::max<size_t>(1, value);
	}

	inline size_t ResolveDesiredDepth(size_t configuredOverride,
		size_t rememberedValue = DEFAULT_DESIRED_DEPTH)
	{
		return configuredOverride > 0 ?
			NormalizeDesiredDepth(configuredOverride) :
			NormalizeDesiredDepth(rememberedValue);
	}

	inline size_t HardCapacity(size_t configuredQueueSize)
	{
		// queue_size is user-visible and is the actual FIFO cap.  A lower
		// steady reserve controls presentation pacing; it must not shrink this.
		return NormalizeDesiredDepth(configuredQueueSize);
	}

	inline size_t ClampDesiredDepthToCapacity(size_t desiredDepth,
		size_t hardCapacity)
	{
		return std::min(NormalizeDesiredDepth(desiredDepth),
			HardCapacity(hardCapacity));
	}

	inline size_t HealthyLowWater(size_t desiredDepth)
	{
		const size_t desired = NormalizeDesiredDepth(desiredDepth);
		return desired > 1 ? desired - 1 : 0;
	}

	inline size_t HealthyHighWater(size_t desiredDepth)
	{
		const size_t desired = NormalizeDesiredDepth(desiredDepth);
		return desired;
	}

	// Capture timing is independent of the chosen output mode.
	inline bool CaptureFlipSource(bool progressive, double hz)
	{
		return progressive && std::isfinite(hz) && hz >= 1.0;
	}

	// A matched progressive stream can spend its reserve when the hardware
	// presenter has space. Startup still primes the entire configured target.
	// The display clock separately decides whether a source timestamp is due.
	inline bool MatchedFlipSlot(bool slot, bool progressive, double sourceHz, double displayHz)
	{
		// Broader than the 200 ppm mode check. This 0.12 Hz at 60 Hz
		// allowance only protects an existing credit or a ready queue head.
		// It cannot enable a repeat clock, scene correction or startup repair.
		return slot && CaptureFlipSource(progressive, sourceHz) &&
			std::isfinite(displayHz) && std::abs(displayHz-sourceHz) <= sourceHz * 0.002;
	}

	// Only startup must stock both stages. The capacity is a hard user
	// limit even if it leaves less room than the requested combined prime.
	inline size_t StartupStock(size_t steady, size_t preroll, size_t flipDepth, size_t capacity)
	{
		const size_t target = ClampDesiredDepthToCapacity(steady, capacity);
		if (!flipDepth) return target;
		const size_t reserve = ClampDesiredDepthToCapacity(std::max(steady, preroll), capacity);
		return reserve + std::min(flipDepth, HardCapacity(capacity) - reserve);
	}

    // These policies require enough room for the future source reserve and
    // every hardware slot. Test before subtracting to avoid unsigned wrap.
    inline bool CanMaintainReserve(size_t reserve, size_t slots, size_t capacity)
    {
        return reserve >= 2 && slots >= 2 && reserve < capacity && slots <= capacity - reserve;
    }

    // Only the matched, progressive 60 Hz worker path uses this policy.
    // The first picture needs all future sources and one spare, not a full
    // swapchain. Leave explicit deeper preroll and smaller queues alone.
    inline bool FreshStartEligible(size_t reserve, size_t preroll, size_t slots,
        size_t capacity, size_t lookahead, double sourceHz, bool settledPath)
    {
        return settledPath && sourceHz >= 59.9 && sourceHz <= 60.1 &&
            slots == 3 && CanMaintainReserve(reserve, slots, capacity) &&
            preroll <= reserve && lookahead <= reserve;
    }

    // The initial Present on a new swapchain consumes a refresh during
    // initialization. On a live re-prime the same chain can accept that
    // picture immediately. Restore one source of stock only at that boundary,
    // within the original startup cap. Steady admission is unchanged.
    inline size_t FreshStartStock(size_t reserve, bool reuseLiveOutput)
    {
        return reserve + (reuseLiveOutput ? 3 : 2);
    }

    // Called only before the first preview in a new generation. Don't use
    // a wall-clock delay to make a frame stale. Require both a complete
    // newer window and proof that the old head has outlived the target.
    template<class Queue>
    size_t StaleStartupPrefix(const Queue& queue, size_t stock, uint64_t generation,
        double sourceHz, int64_t now, int64_t frequency, bool conversionRequired)
    {
        if (!stock || queue.size() <= stock || frequency <= 0 || now <= 0 ||
            !(sourceHz > 0) || !generation) return 0;
        const auto& first = queue.front();
        const auto format = first.activePictureIdentity.sourceFormatGeneration;
        if (!format || !first.sourceSequence) return 0;
        const size_t extra = queue.size() - stock;
        const double period = frequency / sourceHz;
        int64_t previous = 0;
        for (size_t i = 0; i < queue.size(); ++i) {
            const auto& item = queue[i];
            if (item.generation != generation || item.sourceSequence != first.sourceSequence + i ||
                item.activePictureIdentity.sourceFormatGeneration != format ||
                item.cadenceRepeat || item.conversionFailed || item.frame.IsSourceDiscontinuity() ||
                item.callbackQpc <= previous || item.callbackQpc > now ||
                (i && item.callbackQpc - previous > 1.5 * period)) return 0;
            previous = item.callbackQpc;
        }
        if (now - previous >= period || now - queue[extra - 1].callbackQpc < (stock - 0.5) * period ||
            (conversionRequired && !queue[extra].converted)) return 0;
        return extra;
    }

    // The ordinary threshold includes the picture about to be removed.
    // On matched asynchronous playback, protect the requested count of future
    // sources. The existing capture notification releases the queue, with
    // no timer, resampling, or additional capacity.
    inline size_t AdmissionDepth(size_t reserve, size_t capacity, size_t slots, bool matched)
    {
        return matched && CanMaintainReserve(reserve, slots, capacity) ? reserve + 1 : reserve;
    }

    // Only at a real transition. Count sources left AFTER dequeue, not the
    // transient raw size after Present (another capture can arrive meanwhile).
    // Once closed, ordinary clock phase or optional work cannot arm a trim.
    struct ReserveSettlement
    {
        size_t target = 0;
        unsigned remaining = 0;
        unsigned streak = 0;
        unsigned stable = 0;
        size_t excess = 0;
        bool previewRestore = false;

        // Accounting for a late DXGI signal can re-arm observation even
        // when the queue never grew. It is safe to leave that check running
        // on a display-proven steady queue with no pending excess evidence.
        bool BlocksObservedReserve(size_t observed) const
        {
            return remaining && (previewRestore || !observed || target != observed || streak);
        }

        // A composed preview consumes the head at the normal admission
        // depth. Unlike a waitable flip chain, it leaves depth - 1 behind.
        void BeginPreviewRestore(size_t depth, size_t capacity)
        {
            *this = {};
            if (depth < 2 || depth >= capacity) return;
            target = HealthyLowWater(depth);
            remaining = 24;
            previewRestore = true;
        }

        size_t ObservePreview(size_t depth, size_t after, size_t queued, double cycleMs, double periodMs)
        {
            if (!previewRestore) return 0;
            // Ignore the short burst of credits and slow, two-refresh
            // calls while the compositor is waking up.
            const bool reliable = periodMs > 0 && cycleMs >= periodMs * 0.5 &&
                cycleMs <= periodMs * 1.25 && queued > after;
            return Observe(HealthyLowWater(depth), after, queued, reliable);
        }

        void Begin(size_t reserve, size_t slots, size_t capacity)
        {
            *this = {};
            if (!CanMaintainReserve(reserve, slots, capacity))
                return;
            target = reserve;
            remaining = 24;
        }

        size_t Observe(size_t reserve, size_t after, size_t queued, bool reliable)
        {
            if (!remaining || reserve != target) {
                remaining = 0;
                return 0;
            }
            --remaining;
            // Stop as soon as the source reserve is demonstrably established.
            // A later hitch must go through normal recovery.
            stable = reliable && after <= target && queued >= after ? stable + 1 : 0;
            if (stable >= 4) remaining = 0;
            if (!reliable || after <= target || queued < after) {
                streak = 0;
                return 0;
            }
            // DXGI must already be taking one frame per refresh. Four
            // successive excess observations reject the initial credit burst.
            const size_t extra = after - target;
            excess = streak ? (std::min)(excess, extra) : extra;
            if (++streak < 4) return 0;
            remaining = 0;
            return (std::min)(excess, size_t(2));
        }
    };

    // A real backlog correction can be followed by a burst of DXGI credits.
    // Preserve one otherwise retired source while capacity permits, then
    // observe the actual reserve. Never undo a required single-head removal.
    inline size_t RecoveryWithReserve(size_t retire, size_t queued, size_t reserve,
        size_t capacity, size_t slots)
    {
        if (retire < 2 || retire > queued || !CanMaintainReserve(reserve, slots, capacity))
            return retire;
        return queued - retire <= reserve + 2 && queued - retire + 1 < capacity
            ? retire - 1 : retire;
    }

	// The first few source dequeues transfer the extra stock into DXGI.
	// Do not mistake those same sources for stale backlog during that transfer.
	inline size_t TransferTarget(size_t steady, size_t stock, size_t capacity)
	{
		return ClampDesiredDepthToCapacity(std::max(steady, stock), capacity);
	}

	// A real waitable-slot credit permits a fractional lead on matched input.
	// Keep the full-interval clamp even if the hardware returns early.
	inline bool HardwarePacesFlip(bool credit, bool mixing,
		double sourceHz, double displayHz, double leadNs)
	{
		return !mixing && MatchedFlipSlot(credit, true, sourceHz, displayHz) &&
			leadNs >= 0.0 && leadNs < 1.0e9 / displayHz;
	}

	inline bool CanDequeue(size_t queueDepth, size_t desiredDepth,
		bool startupPrefillPending, bool flipSlot = false)
	{
		if (queueDepth == 0)
			return false;

		const size_t desired = NormalizeDesiredDepth(desiredDepth);
		return startupPrefillPending ?
			queueDepth >= desired :
			flipSlot || queueDepth > HealthyLowWater(desired);
	}

	// Before dequeue, prepare the current draw and the two sources the
	// planar uploader will snapshot next (head and successor). This only
	// bounds work on frames already in the FIFO. Admission is independent.
	inline size_t ConversionPreparationDepth(size_t queueDepth,
		size_t desiredDepth, bool planarTransfer = false)
	{
		const size_t window = planarTransfer ? 3 : 1;
		return std::min(queueDepth, std::max(window, desiredDepth));
	}

	// A settled one-source advance retires index 0. The planar uploader
	// then needs the new head and its successor. A capture arriving during
	// Present can be outside the conversion window, even at full reserve.
	// Check identity and known failures on the entire queue independently.
	template<class Continuous, class Converted>
	inline bool SettledAdvanceReady(size_t queued, size_t reserve,
		Continuous continuous, Converted converted)
	{
		if (reserve < 3 || queued < reserve || queued - reserve > 1) return false;
		for (size_t n = 0; n < queued; ++n)
			if (!continuous(n) || (n < 3 && !converted(n))) return false;
		return true;
	}

	inline bool CanDequeuePrepared(size_t queueDepth, size_t desiredDepth,
		bool startupPrefillPending, bool requiresConversion,
		bool converted, bool conversionFailed, bool flipSlot = false)
	{
		return CanDequeue(queueDepth, desiredDepth, startupPrefillPending, flipSlot) &&
			(!requiresConversion || converted || conversionFailed);
	}

	// At startup the measured capture window is empty. Age video against
	// its own progressive input period, independent of the output monitor.
	inline double BacklogSourceRate(double measuredHz, double inputHz, bool progressive)
	{
		if (measuredHz >= 10.0 && measuredHz <= 240.0) return measuredHz;
		return progressive && inputHz >= 10.0 && inputHz <= 240.0 ? inputHz : measuredHz;
	}

	inline double ValidFrameRateOrDefault(double frameRateHz)
	{
		return frameRateHz >= 10.0 && frameRateHz <= 240.0 ?
			frameRateHz : DEFAULT_FRAME_RATE_HZ;
	}

	inline double RenderStallThresholdMs(double frameRateHz)
	{
		const double framePeriodMs =
			1000.0 / ValidFrameRateOrDefault(frameRateHz);
		return std::max(MINIMUM_RENDER_STALL_MS, framePeriodMs * 2.0);
	}

	inline double StaleBacklogAgeThresholdMs(double frameRateHz, size_t desiredDepth = 1)
	{
		const double framePeriodMs =
			1000.0 / ValidFrameRateOrDefault(frameRateHz);
		// Age includes the intentional lookahead reserve. A normal 24-to-60 Hz
        // three-output cycle can temporarily leave one extra queued source.
        // Permit that bounded phase excursion without changing the target depth;
        // a genuine two-source-period render stall still recovers immediately.
        const double reserveAgeMs =
            (static_cast<double>(NormalizeDesiredDepth(desiredDepth)) + 1.0) * framePeriodMs;
        return std::max(std::max(MINIMUM_STALE_BACKLOG_AGE_MS, framePeriodMs * 3.0),
            reserveAgeMs);
	}

	inline bool ShouldRecoverBacklog(size_t queueDepth, size_t desiredDepth,
		double oldestQueuedAgeMs, double renderCycleMs, double frameRateHz)
	{
		if (queueDepth <= NormalizeDesiredDepth(desiredDepth))
			return false;
		return renderCycleMs >= RenderStallThresholdMs(frameRateHz) ||
			oldestQueuedAgeMs >= StaleBacklogAgeThresholdMs(frameRateHz, desiredDepth);
	}

	// Inspect all heads at one fixed observation time. A single old entry
	// cannot authorize discarding newer ones. True stalls retain the full
	// flush, including the existing cancellation of pending repeats.
	template<class Queue, class AgeMs>
	size_t RecoveryDropCount(const Queue& queue, size_t target,
		double cycleMs, double hz, AgeMs ageMs)
	{
		target = NormalizeDesiredDepth(target);
		if (queue.size() <= target) return 0;
		const size_t excess = queue.size() - target;
		if (cycleMs >= RenderStallThresholdMs(hz)) return excess;
		size_t n = 0;
		while (n < excess && !queue[n].cadenceRepeat &&
			ShouldRecoverBacklog(queue.size() - n, target, ageMs(queue[n]), cycleMs, hz))
			++n;
		return n;
	}

	inline bool TryParsePositiveSize(const std::string& value, size_t& parsedValue)
	{
		if (value.empty())
			return false;
		for (const char character : value)
		{
			if (character < '0' || character > '9')
				return false;
		}

		errno = 0;
		char* end = nullptr;
		const unsigned long long parsed = std::strtoull(value.c_str(), &end, 10);
		if (errno != 0 || end == value.c_str() || *end != '\0' || parsed == 0 ||
			parsed > static_cast<unsigned long long>(
				std::numeric_limits<size_t>::max()))
			return false;

		parsedValue = static_cast<size_t>(parsed);
		return true;
	}
}
