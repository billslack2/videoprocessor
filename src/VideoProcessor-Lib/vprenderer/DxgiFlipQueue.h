#pragma once

#include <windows.h>
#include <dxgi1_3.h>
#include <cstdint>
#include <cmath>
#include <atomic>
#include <memory>
#include <cstddef>
#include <MotionConfig.h>
#include <PresentationRates.h>

// DXGI owns the FIFO of immutable submitted backbuffers. Only the render thread
// touches the immediate context or submits. A slot is capacity, never a clock,
// a source timestamp, or evidence that a particular image was displayed.
class DxgiFlipQueue
{
public:
    struct Signal {
        HANDLE handle = nullptr;
        ~Signal() { if (handle) CloseHandle(handle); }
    };
    using Lease = std::shared_ptr<Signal>;

    // Only a successful timeout fallback can leave an unmatched signal.
    // One subsequent signal belongs to that submitted frame. Clear on
    // replacement or failure. A second bypass never arms another wait.
    struct LateCredit
    {
        // A slow display can take longer than the watchdog on a healthy
        // refresh. Only an actual, successful uncredited submission can
        // owe a signal. Never start a loop of timeout -> repay -> timeout.
        static bool Eligible(double sourceHz, double displayHz)
        {
            return PresentationConfig::MatchedCaptureRate(sourceHz, displayHz);
        }
        // Account for the actual submission, independently of capture queue
        // settlement. Auto can be configured while there is no temporal pass.
        static bool DirectSubmission(double sourceHz, double displayHz,
                                     bool temporalActive, bool refreshClockActive)
        {
            return !temporalActive && !refreshClockActive && Eligible(sourceHz, displayHz);
        }
        // Native 60 emits exactly one progressive output per input. The
        // caller supplies zero Hz for a repeat, interlaced or failed draw.
        // Test the actual path too, since a configured mode can be bypassed.
        static bool Native60Submission(double sourceHz, double displayHz,
                                       const MotionConfig::Settings& motion, bool filmFiActive,
                                       bool progressiveMix, std::size_t outputs, bool refreshClockActive)
        {
            return filmFiActive && progressiveMix && motion.Native60() && outputs == 1 &&
                !refreshClockActive && MotionConfig::SportsRate(sourceHz) &&
                MotionConfig::SportsRate(displayHz) && Eligible(sourceHz, displayHz);
        }
        bool recovering = false;
        bool owed = false;
        bool nativeDebt = false, immediateOnly = false;
        void Submitted(bool reconcile, bool timeout, HRESULT result, bool native60 = false)
        {
            const bool accepted = reconcile && timeout && result == S_OK;
            // A second Native 60 watchdog Present can itself leave a signal.
            // The next dequeue may retire it ONLY if it is already signalled.
            // Clear nativeDebt here so that a third timeout cannot chain.
            immediateOnly = accepted && native60 && recovering && nativeDebt;
            owed = accepted && !recovering;
            nativeDebt = owed && native60;
            recovering = false;
        }
        bool ProbeResult(DWORD result)
        {
            if (!immediateOnly) return false;
            immediateOnly = false;
            recovering = result == WAIT_OBJECT_0;
            return recovering;
        }
        bool Consume(DWORD result)
        {
            if (!owed || result != WAIT_OBJECT_0) return false;
            owed = false;
            recovering = true;
            return true;
        }
    };

    // Access under renderMutex except the published depth and eligibility bit. A waiter
    // retains only the signal (never the old swapchain or a backbuffer).
    void Reset()
    {
        eligible.store(false, std::memory_order_release);
        verifiedDepth.store(0, std::memory_order_release);
        signal.reset();
        lateCredit = {};
        reserved = false;
        waitStart = 0;
        waitMs = creditMs = maxLeadMs = 0.0;
        bypass = slotTimeout = false;
        softwareMs = 0;
        readyAt = 0;
    }

    bool Attach(IDXGISwapChain* chain, UINT depth)
    {
        Reset();
        DXGI_SWAP_CHAIN_DESC desc{};
        if (!chain || FAILED(chain->GetDesc(&desc)) ||
            !(desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) ||
            (desc.SwapEffect != DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL &&
             desc.SwapEffect != DXGI_SWAP_EFFECT_FLIP_DISCARD) ||
            desc.BufferCount < depth + 1) return false;
        auto next = std::make_shared<Signal>();
        IDXGISwapChain2* chain2 = nullptr;
        if (FAILED(chain->QueryInterface(IID_PPV_ARGS(&chain2)))) return false;
        UINT actual = 0;
        if (SUCCEEDED(chain2->SetMaximumFrameLatency(depth)) &&
            SUCCEEDED(chain2->GetMaximumFrameLatency(&actual)) && actual == depth)
            next->handle = chain2->GetFrameLatencyWaitableObject();
        chain2->Release();
        if (!next->handle) return false;
        signal = std::move(next);
        verifiedDepth.store(actual, std::memory_order_release);
        return true;
    }

    UINT Depth() const { return verifiedDepth.load(std::memory_order_acquire); }
    bool Active() const { return !!signal; }
    bool HasCredit() const { return signal && reserved && !bypass; }
    bool Elastic() const { return eligible.load(std::memory_order_acquire); }
    void AllowElastic(bool allow) { eligible.store(allow && HasCredit(), std::memory_order_release); }
    Lease CurrentSignal() const { return signal; }
    Lease Pending() const { return reserved ? nullptr : signal; }
    bool Same(const Lease& lease) const { return signal && signal == lease; }

    static int64_t Now()
    {
        LARGE_INTEGER value{};
        QueryPerformanceCounter(&value);
        return value.QuadPart;
    }
    static double Ms(int64_t ticks)
    {
        static const double scale = [] {
            LARGE_INTEGER f{};
            QueryPerformanceFrequency(&f);
            return 1000.0 / f.QuadPart;
        }();
        return ticks * scale;
    }

    static int64_t NowNs() { return std::llround(Ms(Now()) * 1.0e6); }

    // Called with the render lock released for the normal path. A stale signal
    // cannot admit work against a newly created chain.
    static DWORD Wait(const Lease& lease, DWORD timeout, const Lease& upload = {})
    {
        // DXGI wins simultaneous signals. The second event is only an
        // opportunity to stage a source and cannot grant display credit.
        if (upload) {
            const HANDLE signals[]={lease->handle,upload->handle};
            return WaitForMultipleObjects(2,signals,FALSE,timeout);
        }
        return WaitForSingleObjectEx(lease->handle, timeout, FALSE);
    }
    void BeginWait() { if (!waitStart) waitStart = Now(); }
    bool Complete(const Lease& lease, DWORD result)
    {
        if (!Same(lease) || reserved) return false;
        const auto now = Now();
        if (result == WAIT_TIMEOUT && Ms(now - waitStart) < 20.0) return false;
        waitMs = creditMs = Ms(now - waitStart);
        maxLeadMs = 0.0;
        waitStart = 0;
        readyAt = now;
        // A minimized or removed display must not wedge shutdown waiting for a
        // credit. Use one checked, conventional Present to observe its status.
        slotTimeout = result == WAIT_TIMEOUT;
        softwareMs = 0;
        bypass = result != WAIT_OBJECT_0;
        if (bypass) ++waitFailures;
        reserved = true;
        return true;
    }

    // A chain may be replaced inside RenderLocked after normal slot admission.
    // Also covers transition clears and repeats within a multi-output batch.
    void EnsureSlot()
    {
        if (auto pending = Pending()) {
            BeginWait();
            Complete(pending, Wait(pending, 21));
        }
    }

    // Only the interruptible, pre-dequeue loop can account for a late
    // signal. Keep the original wait start and its existing timeout budget.
    bool ReconcileLateCredit(const Lease& lease, DWORD result)
    {
        return Same(lease) && !reserved && lateCredit.Consume(result);
    }

    bool LateSignalOwed() const { return lateCredit.owed; }
    bool ImmediateProbePending() const { return lateCredit.immediateOnly; }
    // Called at most once before the pre-dequeue wait, under renderMutex.
    // No waiting for the optional probe. The regular watchdog is unchanged.
    bool ProbeImmediateSignal(const Lease& lease)
    {
        if (!lateCredit.immediateOnly || !Same(lease) || reserved || waitStart) return false;
        return lateCredit.ProbeResult(Wait(lease, 0));
    }

    // Only after a proven timeout surplus and a normal third-slot wait.
    // The following source must acquire its own slot in the ordinary way.
    bool RetireReservedMotionCredit()
    {
        if (!HasCredit() || TimedOut() || lateCredit.owed || lateCredit.recovering || lateCredit.immediateOnly) return false;
        reserved=false;
        eligible.store(false,std::memory_order_release);
        return true;
    }

    // Reserve an already free slot for the next FIFO head. Unlike a
    // retired spare this credit is carried through the normal Present.
    // A failed poll must leave the watchdog and any late signal intact.
    bool ReserveReadySlot()
    {
        auto pending = Pending();
        if (!pending || waitStart || lateCredit.owed || lateCredit.recovering || lateCredit.immediateOnly ||
            bypass || Wait(pending, 0) != WAIT_OBJECT_0) return false;
        BeginWait();
        return Complete(pending, WAIT_OBJECT_0);
    }

    // Only after independently confirming an extra refresh. Never wait for
    // another signal here or spend one assigned to a submitted fallback.
    bool TryRetireSpare()
    {
        auto pending = Pending();
        return pending && !lateCredit.owed && !lateCredit.immediateOnly && Wait(pending, 0) == WAIT_OBJECT_0;
    }

    HRESULT Present(IDXGISwapChain* chain, bool reconcileLateCredit = false, bool native60 = false)
    {
        const bool async = HasCredit();
        const bool timedOut = reserved && TimedOut();
        reserved = false;
        eligible.store(false, std::memory_order_release);
        if (!chain) {
            lateCredit = {};
            return E_POINTER;
        }
        HRESULT hr = chain->Present(1, async ? DXGI_PRESENT_DO_NOT_WAIT : 0);
        // A rejected nonblocking call did not transfer ownership. Finish the
        // SAME backbuffer once, without rendering a duplicate or losing its ID.
        if (async && (hr == DXGI_ERROR_WAS_STILL_DRAWING || hr == DXGI_ERROR_INVALID_CALL)) {
            ++busyRetries;
            hr = chain->Present(1, 0);
        }
        lateCredit.Submitted(reconcileLateCredit && Active(), timedOut, hr, native60);
        return hr;
    }

    // A capture timestamp hold is part of slot admission. Keep it separate from
    // render cost while preserving the original end-to-end gap measurements.
    void FinishPacing(double leadMs)
    {
        if (reserved && readyAt) {
            const auto now = Now();
            if (leadMs > maxLeadMs) maxLeadMs = leadMs;
            waitMs += Ms(now - readyAt);
            readyAt = now;
        }
    }

    double CreditWaitMs() const { return creditMs; }
    double PacingMs() const { return waitMs - creditMs; }
    double MaxLeadMs() const { return maxLeadMs; }
    bool TimedOut() const { return slotTimeout; }
    void AddSoftwareWait(double ms) { if (reserved) softwareMs+=ms; }
    double SoftwareWaitMs() const { return softwareMs; }
    bool Bypassed() const { return bypass; }
    double LastWaitMs() const { return waitMs; }
    int64_t ReadyAt() const { return readyAt; }
    uint64_t waitFailures = 0, busyRetries = 0;
private:
    Lease signal;
    LateCredit lateCredit;
    std::atomic<UINT> verifiedDepth{0};
    std::atomic_bool eligible{false};
    bool reserved = false, bypass = false;
    bool slotTimeout = false;
    double softwareMs = 0;
    int64_t waitStart = 0, readyAt = 0;
    double waitMs = 0.0, creditMs = 0.0, maxLeadMs = 0.0;
};
