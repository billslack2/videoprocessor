#pragma once
#include <PresentationRates.h>
#include <cmath>
#include <cstdint>
#include <cstddef>

// Carry only scanout phase across an intentional live FIFO reset. Never
// transplant a delay, a frame or a controller vote into the next generation.
namespace RefillPhase
{
    struct Clock {
        int64_t screen = 0, frequency = 0;
        double hz = 0;
        uint64_t generation = 0, revision = 0, viewport = 0;
        size_t reserve = 0;
    };

    struct Plan {
        int64_t release = 0, target = 0;
        explicit operator bool() const { return target > 0; }
    };

    inline bool Supported(double hz)
    {
        using PresentationConfig::MatchedSourceRate;
        return MatchedSourceRate(24000.0/1001, hz) || MatchedSourceRate(24, hz) ||
               MatchedSourceRate(60000.0/1001, hz) || MatchedSourceRate(60, hz);
    }

    constexpr double MinimumLead = 0.125;

    // Use the same callback origin as Schedule. A small deadband at either
    // edge avoids flipping a full refresh on timestamp quantization alone.
    inline bool Outside(double callbackMs, double dequeueMs, size_t reserve, double hz)
    {
        if (!Supported(hz) || reserve < 2 || reserve > 16 || !(callbackMs > dequeueMs)) return false;
        const double queued = dequeueMs*hz/1000.0 - reserve;
        const double lead = callbackMs*hz/1000.0 - (reserve+2);
        // A full FIFO can wait a fraction of a period for its presentation
        // slot. This is part of end-to-end latency, not a different source.
        // Require the actual reserve and stay within its capture interval.
        // Late dequeues can only demonstrate excess, never a short queue.
        if (!(queued > -0.125 && queued < 1.0)) return false;
        return (queued < 0.125 && lead < MinimumLead-0.04) || lead > MinimumLead+1.04;
    }

    // The capture clock precedes the callback. Use both timestamps from the
    // same source. Only this matched three-slot path has a known transfer cost.
    struct DelayTarget {
        double center = 0, requested = 0, tolerance = 0, error = 0;
        bool retry = false, preferCurrent = false;
        explicit operator bool() const { return center > 0; }
    };

    inline DelayTarget Target(double totalMs, double callbackMs, double dequeueMs,
                              size_t reserve, double hz, int expectedMs)
    {
        if (!Supported(hz) || reserve < 2 || reserve > 16 ||
            !(totalMs >= callbackMs && callbackMs > dequeueMs && dequeueMs > 0)) return {};
        const double period = 1000.0 / hz;
        const double delivery = totalMs - callbackMs;
        const double queued = dequeueMs / period - reserve;
        if (!(delivery <= period * (hz < 30 ? 0.25 : 0.35) &&
              queued > -0.125 && queued <= 2.25)) return {};
        // The first eligible refresh is at or after full stock plus the
        // scheduling margin. A user preference cannot demand extra buffering
        // or a smaller reserve. Compare candidate edges in capture time.
        const double first = (reserve + 2 + MinimumLead) * period + delivery;
        const double center = first + period * 0.5;
        const double requested = expectedMs > 0 ?
            (expectedMs < first ? first : expectedMs > first + period ? first + period : expectedMs)
            : center;
        const double error = totalMs - requested;
        const double tolerance = 0.60 * period;
        // A late display is recoverable only if the previous edge is
        // admissible and closer. An underfilled queue needs independent
        // reserve evidence, never just a positive delay preference.
        // A preference can retain a naturally occurring slightly later
        // phase if it is already a match. Never add a buffer to meet it,
        // forgive a missing reserve, or adopt a whole extra period.
        // A clamped, unattainable value never licenses extra latency.
        // Keep the same 0.10-period guard around an entire refresh that
        // the measured one-frame hold detector uses.
        const bool preferCurrent = expectedMs > center && expectedMs <= first + period &&
            totalMs >= first && totalMs < center + 0.90 * period &&
            std::abs(queued) <= 0.125 && std::abs(error) <= tolerance;
        const bool earlier = !preferCurrent && totalMs - period >= first &&
            (error > tolerance || totalMs > center + tolerance);
        return {center,requested,tolerance,error,earlier,preferCurrent};
    }

    // A startup can carry surplus sources above the configured reserve.
    // These are diagnostic only. Never pass them to scene or reserve learning
    // as a settled source. Require both FIFO age and a long presentation lead.
    inline bool StartupSurplus(double total, double lead, double callback, double dequeue,
                               size_t reserve, double hz)
    {
        if (!Target(total,callback,dequeue,reserve,hz,0)) return false;
        const double scale=hz/1000.0;
        // At two or more excess refreshes the oldest source can alternate
        // across the reserve boundary as the driver blocks in the draw.
        // Require stronger capture age before accepting that narrower FIFO.
        const bool deep = total*scale-reserve >= 5.5;
        const double minimum = deep ? 0.60 : 0.875;
        return hz < 30 && lead*scale >= (deep ? 3.25 : 3.45) && lead*scale <= 5.0 &&
            dequeue*scale-reserve >= minimum && callback*scale-reserve >= 4.0 &&
            callback*scale-reserve <= 6.25 && callback-dequeue >= lead;
    }

    // Keep the correction deadline tied to the original signal. Even a
    // fallback release at that deadline gets a passive verification window.
    // No polling tick extends the correction budget or the attempt limit.
    class Verification {
        uint64_t end = 0, observeUntil = 0, next = 0, generation = 0, revision = 0;
        unsigned attempts = 0;
    public:
        void Begin(uint64_t requested, uint64_t now, uint64_t renderer, uint64_t target) {
            end = requested+5000;
            generation = renderer;
            revision = target;
            attempts = 0;
            Arm(now);
        }
        void Restarted(uint64_t now) { ++attempts; Arm(now); }
        bool Take(uint64_t now, uint64_t renderer, uint64_t target) {
            if (now >= observeUntil || generation != renderer || revision != target) next=0;
            if (!next || now<next) return false;
            next = now+100 < observeUntil ? now+100 : 0;
            return true;
        }
        bool CanCorrect(uint64_t now) const { return attempts < 2 && now+500 < end; }
        unsigned Attempts() const { return attempts; }
        uint64_t Next() const { return next; }
    private:
        void Arm(uint64_t now) {
            observeUntil = now+3000 > end ? now+3000 : end;
            next = now+1000;
        }
    };

    // The old pending flips can reach the observer after reset. They can
    // supply phase only for the immediately following queue on that output.
    template<class Delay>
    inline bool Bind(Clock& clock, const Delay& last, int64_t frequency, int64_t now,
                     uint64_t epoch, uintptr_t chain)
    {
        if (!clock.generation || !clock.revision || !chain || frequency <= 0 ||
            !last.MatchesOutput(clock.generation-1,epoch,clock.revision-1,clock.viewport,chain) ||
            last.mode != 3 || last.phaseSince <= 0 || last.screen-last.phaseSince < frequency/2 ||
            !last.Recent(now,frequency/2)) return false;
        clock.screen = last.screen;
        clock.frequency = frequency;
        return true;
    }

    // The normal stock is reserve + three. With reserve + two available,
    // use the unused part of the existing last capture interval for work.
    // Target the first refresh at least 1/8 period beyond normal release.
    // Opening 7/8 period before that refresh puts the previous edge behind
    // us, even for very cheap frames. Never extend ordinary admission.
    inline Plan Schedule(const Clock& clock, int64_t callback, int64_t now)
    {
        if (clock.frequency <= 0 || clock.screen <= 0 || !Supported(clock.hz) ||
            clock.reserve < 2 || clock.reserve > 16 || callback <= 0 || callback > now ||
            clock.screen > now || now - clock.screen > clock.frequency / 2) return {};
        const double period = clock.frequency / clock.hz;
        const double normal = (clock.reserve + 2) * period;
        if (now - callback >= normal || now - callback < normal - 1.25 * period) return {};
        const double edge = ((callback - clock.screen) + normal) / period;
        const double target = std::ceil(edge + MinimumLead) * period;
        const double release = target - 0.875 * period;
        if (release >= callback - clock.screen + normal ||
            target - (now - clock.screen) < 0.60 * period) return {};
        return {clock.screen + std::llround(release), clock.screen + std::llround(target)};
    }

    // During transfer the oldest buffered frame includes the intentional
    // refill lead. Age alone cannot justify removing it if the current draw
    // is already submitted ahead of its chosen refresh. No hold or wait.
    inline bool TransferringOnTime(const Clock& clock, const Plan& plan,
        uint64_t first, uint64_t source, size_t stock, size_t queued, int64_t now)
    {
        if (!stock || !first || source<first || !plan || clock.frequency<=0 ||
            !Supported(clock.hz) || queued<=clock.reserve || queued>clock.reserve+2 ||
            source-first>=clock.reserve+2 || now<plan.release) return false;
        const double period=clock.frequency/clock.hz;
        return now-plan.target < static_cast<double>(source-first)*period;
    }

    template<class Queue>
    inline bool Ready(const Clock& clock, const Queue& queue, uint64_t generation,
                      uint64_t revision, uint64_t viewport, size_t reserve, unsigned slots,
                      size_t preroll, size_t future, double displayHz, double captureHz)
    {
        if (!clock.screen || clock.frequency <= 0 || generation != clock.generation ||
            revision != clock.revision || viewport != clock.viewport || slots != 3 ||
            reserve != clock.reserve || preroll > reserve || future > reserve ||
            reserve < 2 || queue.size() != reserve + 2 ||
            !PresentationConfig::SameCaptureMode(captureHz, displayHz, clock.hz)) return false;
        const auto& first = queue.front();
        const auto format = first.activePictureIdentity.sourceFormatGeneration;
        if (!format || !first.sourceSequence) return false;
        const double period = clock.frequency / clock.hz;
        size_t n = 0;
        for (const auto& q : queue) {
            if (q.generation != generation || q.sourceSequence != first.sourceSequence+n ||
                q.activePictureIdentity.sourceFormatGeneration != format ||
                q.conversionFailed || q.cadenceRepeat || q.frame.IsSourceDiscontinuity() ||
                q.callbackQpc <= 0 || std::abs((q.callbackQpc - first.callbackQpc) - n * period) > period * 0.2)
                return false;
            ++n;
        }
        return true;
    }
}
