#pragma once

#include "DisplayRefreshRatePolicy.h"
#include "OsdTimingPolicy.h"
#include "DisplayDelayTrend.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <string>

// OSD-only estimate: average signed rate error before taking its reciprocal.
// Averaging individual intervals would over-weight nearly matched samples.
class CadenceIntervalEstimate
{
public:
    struct Contract
    {
        std::wstring monitor;
        double captureNominalHz = 0.0;
        double displayNominalHz = 0.0;
        double overrideHz = 0.0;
        int rateSource = 0;
        uint64_t signalGeneration = 0; // advances even on same-format HDMI reacquisition

        bool operator==(const Contract& other) const
        {
            return signalGeneration == other.signalGeneration && monitor == other.monitor &&
                captureNominalHz == other.captureNominalHz &&
                displayNominalHz == other.displayNominalHz &&
                overrideHz == other.overrideHz && rateSource == other.rateSource;
        }
    };

    // Diagnostics can accumulate validated physical measurements while the
    // longer scene-correction phase-confidence gate is still warming.
    static double SelectPhysicalDisplayRate(const DisplayRefreshRateResult& phase,
        const DisplayRefreshRateResult& readiness,
        const DisplayRefreshRateResult& startup)
    {
        if (phase.decision == DisplayRefreshRateDecision::Accepted)
            return phase.selectedRateHz;
        if (readiness.readinessValidated)
            return readiness.readinessRateHz;
        if (startup.startupValidated)
            return startup.startupRateHz;
        return 0.0;
    }

    void Reset()
    {
        m_trend.Reset();
        m_samples.clear();
        m_started = false;
        m_waitingForRates = false;
        m_ratesPaused = false;
        m_initialDifferenceHz = 0.0;
    }

    // No contribution from renderer downtime. The next Update still
    // validates the complete physical contract, including the input signal.
    void PauseRenderer(const char* reason="renderer_transition")
    {
        if (!m_started || !m_contract.signalGeneration) { Reset(); return; }
        m_ratesPaused = true;
        m_trend.PauseRenderer(reason);
    }

    void Update(uint64_t nowMs, double captureHz, double displayHz,
        const Contract& contract, bool waitingForRates = false,
        const ObservedVideoDelayV1* observed = nullptr)
    {
        // Contract changes and actual restarts invalidate old measurements.
        // A reset merely pauses fresh evidence while the timing trackers recover.
        if (m_started && (!(contract == m_contract) || nowMs < m_lastMs))
            Reset();
        if (!std::isfinite(captureHz) || !std::isfinite(displayHz) ||
            captureHz <= 0.0 || displayHz <= 0.0)
        {
            if (waitingForRates && m_started)
            {
                // Same active input and output. Require a fresh, validated
                // endpoint before using any retained observations.
                m_trend.Miss();
                m_ratesPaused = true;
                return; // Display the established estimate; add no synthetic evidence.
            }
            Reset();
            m_waitingForRates = waitingForRates;
            return;
        }
        // Preserve the rate estimate in parallel. An override or another renderer
        // always wins. A missed UI read falls back immediately and never votes.
        if (observed && contract.rateSource == 3 && contract.overrideHz == 0.0 &&
            PresentationConfig::SameCaptureMode(captureHz, displayHz, observed->hz))
            m_trend.Observe(*observed, captureHz, contract.signalGeneration &&
                !contract.monitor.empty() && contract.captureNominalHz>0 && contract.displayNominalHz>0);
        else if (!observed && contract.rateSource == 3 && contract.overrideHz == 0.0 &&
            PresentationConfig::MatchedCaptureRate(captureHz, displayHz))
            m_trend.Miss();
        else
            m_trend.Reset();
        if (m_started && (m_ratesPaused || nowMs - m_lastMs > 5000))
        {
            m_lastMs = nowMs;
            m_ratesPaused = false;
            return; // Never weight the unmeasured reset gap as a fresh observation.
        }
        if (!m_started)
        {
            m_initialDifferenceHz = captureHz - displayHz;
            m_contract = contract;
            m_lastMs = nowMs;
            m_started = true;
            return;
        }
        // UI-triggered refreshes cannot add extra weight or unbounded samples.
        if (nowMs - m_lastMs < 1000)
            return;
        m_samples.push_back({m_lastMs, nowMs, captureHz - displayHz});
        m_lastMs = nowMs;
        // Keep the ten-minute rate fallback independent of the longer
        // segmented display-delay fit. Overrides and madVR use three.
        const uint64_t windowMs = contract.rateSource == 3 && contract.overrideHz == 0.0
            ? 600000 : 180000;
        const uint64_t cutoff = nowMs > windowMs ? nowMs - windowMs : 0;
        while (!m_samples.empty() && m_samples.front().endMs <= cutoff)
            m_samples.pop_front();
        if (!m_samples.empty())
            m_samples.front().startMs = (std::max)(m_samples.front().startMs, cutoff);
    }

    double EvidenceSeconds() const
    {
        uint64_t evidenceMs = 0;
        for (const auto& sample : m_samples)
            evidenceMs += sample.endMs - sample.startMs;
        return evidenceMs / 1000.0;
    }

    bool HoldingMeasurements() const { return m_ratesPaused; }

    bool RecoveringTrend() const { return m_trend.Recovering(); }
    unsigned MissedReads() const { return m_trend.MissedReads(); }
    const char* PauseReason() const { return m_trend.PauseReason(); }
    const ObservedVideoDelayV1& LastObservation() const { return m_trend.Last(); }
    bool UsingTrend() const { return m_trend.Ready(); }
    double TrendSeconds() const { return m_trend.Seconds(); }
    double EstimatedDifferenceHz() const {
        return UsingTrend() ? m_trend.DifferenceHz() : MeanDifferenceHz();
    }

    // Never turn a rates-only fallback or a short regression into a countdown.
    // Allow one UI observation interval at the edge of ten minutes.
    double ProjectionHz() const {
        return UsingTrend() && TrendSeconds() >= DisplayDelayTrend::ProjectionSeconds
            ? m_trend.DifferenceHz() : 0.0;
    }

    double MeanDifferenceHz() const
    {
        double weighted = 0.0;
        double duration = 0.0;
        for (const auto& sample : m_samples)
        {
            const double ms = static_cast<double>(sample.endMs - sample.startMs);
            weighted += sample.differenceHz * ms;
            duration += ms;
        }
        return duration > 0.0 ? weighted / duration : m_initialDifferenceHz;
    }

    std::wstring Text(bool warmingEnabled = OsdTimingPolicy::WarmingEnabled) const
    {
        if (!m_started)
            return warmingEnabled && m_waitingForRates ? L"Warming" : L"Unavailable";
        if (warmingEnabled && EvidenceSeconds() < 30.0)
            return L"Warming";
        const double difference = EstimatedDifferenceHz();
        if (difference == 0.0)
            return L"No drift measured";
        const double seconds = 1.0 / std::fabs(difference);
        // Very small rate differences do not justify second-level precision.
        // Preserve the direction even when the interval exceeds two days.
        if (std::round(seconds) > 172800.0)
            return difference > 0.0 ? L"Drop interval >48h" : L"Repeat interval >48h";
        return std::wstring(difference > 0.0 ? L"Drop every " : L"Repeat every ") +
            FormatInterval(seconds);
    }

    static std::wstring FormatInterval(double seconds)
    {
        if (seconds < 1.0)
            return L"<1s";
        const uint64_t total = static_cast<uint64_t>(std::round(seconds));
        const uint64_t hours = total / 3600;
        const uint64_t minutes = total % 3600 / 60;
        const uint64_t secs = total % 60;
        return (hours ? std::to_wstring(hours) + L"h" : L"") +
            (hours || minutes ? std::to_wstring(minutes) + L"m" : L"") +
            std::to_wstring(secs) + L"s";
    }

private:
    struct Sample { uint64_t startMs; uint64_t endMs; double differenceHz; };
    DisplayDelayTrend m_trend;
    std::deque<Sample> m_samples;
    Contract m_contract;
    uint64_t m_lastMs = 0;
    double m_initialDifferenceHz = 0.0;
    bool m_started = false;
    bool m_waitingForRates = false;
    bool m_ratesPaused = false;
};
