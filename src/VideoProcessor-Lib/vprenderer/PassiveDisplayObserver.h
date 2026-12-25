#pragma once
#include "PassiveDisplayStatistics.h"
#include <memory>
namespace PassiveDisplayStatistics { struct PhaseWindow; }

// All process creation, pipe I/O, event correlation and publication is performed
// by a background worker. The render thread only copies a bounded intent.
class PassiveDisplayObserver
{
public:
    PassiveDisplayObserver() noexcept;
    ~PassiveDisplayObserver();
    PassiveDisplayObserver(const PassiveDisplayObserver&) = delete;
    PassiveDisplayObserver& operator=(const PassiveDisplayObserver&) = delete;
    void Start(); // Build/lifecycle thread, never the render loop.
    void Submit(const PassiveDisplayStatistics::OutputIntent& intent) noexcept;
    // UI boundary only. The observer worker owns all helper lifecycle work.
    void SetPreviewSuspended(bool suspended) noexcept;
    DisplayCountersV2 Snapshot(bool reset, PresentationHeadroomV5* headroom = nullptr,
        DisplayCadenceV1* cadence = nullptr) const;
    PassiveDisplayStatistics::DisplayDelay LatestDelay() const;
    void RequestCutUpdate() const noexcept;
    bool TrySample(PassiveDisplayStatistics::DisplayDelay&, DisplayCountersV1&, int64_t&,
        PassiveDisplayStatistics::PhaseWindow* window=nullptr, const char** failure=nullptr,
        bool firstMotion=false) const;
private:
    struct State;
    std::unique_ptr<State> state;
};
