#pragma once
#include <cmath>

// Rate comparisons select a policy. They never generate presentation deadlines.
namespace PresentationConfig
{
    // A threshold crossing is only a candidate. Confirmation and a safe
    // cut are still required by the renderer.
    inline constexpr double SceneCorrectionFrames = 0.65;

    // Allow normal oscillator/measurement error while distinguishing 60 from
    // 60000/1001. This selects a presentation mode; it never adjusts a rate.
    inline bool MatchedSourceRate(double sourceHz, double displayHz)
    {
        constexpr double maxRelativeError = 200.0e-6;
        return std::isfinite(sourceHz) && sourceHz > 0.0 && std::isfinite(displayHz) &&
            std::abs(displayHz - sourceHz) <= sourceHz * maxRelativeError;
    }
    inline bool MatchedCaptureRate(double captureHz, double displayHz)
    {
        return captureHz >= 10.0 && captureHz <= 240.0 &&
            displayHz >= 10.0 && displayHz <= 500.0 &&
            MatchedSourceRate(captureHz, displayHz);
    }
    // A matched pair can switch rates together. A saved delay or pending
    // correction is valid only at the rate where it was measured.
    inline bool SameCaptureMode(double captureHz, double displayHz, double referenceHz)
    {
        return MatchedCaptureRate(captureHz, displayHz) && MatchedSourceRate(referenceHz, displayHz);
    }
}
