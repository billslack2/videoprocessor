#pragma once
#include "PassiveDisplayStatistics.h"
#include <memory>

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
    DisplayCountersV1 Snapshot(bool reset) const;
    PassiveDisplayStatistics::DisplayDelay LatestDelay() const;
#if defined(VP_SCENE_CORRECTION)
    bool TrySample(PassiveDisplayStatistics::DisplayDelay&, DisplayCountersV1&, int64_t&) const;
#endif
private:
    struct State;
    std::unique_ptr<State> state;
};
