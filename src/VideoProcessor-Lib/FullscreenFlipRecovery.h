#pragma once
#include "PlaybackCounters.h"
#include <windows.h>

// UI timer only. A frame reported as Composed Flip is a reason to inspect
// the host, never a reason to rebuild its swapchain or claim input focus.
class FullscreenFlipRecovery
{
public:
    enum class Action { None, Inspect, Restored, Unconfirmed };

    void SetPreferred(bool value)
    {
        if (preferred == value) return;
        *this = {};
        preferred = value;
    }
    bool Preferred() const { return preferred; }

    Action Observe(const ObservedVideoDelayV1* sample, uint64_t now)
    {
        if (!preferred) return Action::None;
        if (!sample || !sample->counts.fresh || sample->counts.error ||
            !sample->chain || !sample->monitor || sample->screen<=0 ||
            (sample->mode!=3 && sample->mode!=4)) {
            // A missed try-lock must not replenish the retry budget.
            composed=false;
            return Action::None;
        }
        if (chain!=sample->chain || monitor!=sample->monitor ||
            generation!=sample->generation || epoch!=sample->epoch) {
            ClearObservation();
            chain=sample->chain;
            monitor=sample->monitor;
            generation=sample->generation;
            epoch=sample->epoch;
        }
        if (sample->screen<=screen) return Action::None;
        screen=sample->screen;
        if (sample->mode==3) { // PresentMon Hardware_Independent_Flip
            const bool restored=pending;
            ClearObservation();
            return restored ? Action::Restored : Action::None;
        }
        if (pending && now>=nextAttempt) {
            pending=false;
            return Action::Unconfirmed;
        }
        if (!composed) {
            composed=true;
            nextCheck=now+750;
        }
        if (now<nextCheck || now<nextAttempt || attempts>=2) return Action::None;
        nextCheck=now+1000;
        return Action::Inspect;
    }

    void Attempted(uint64_t now)
    {
        ++attempts;
        pending=true;
        nextAttempt=now+5000;
    }

    // Only the small exposed lip of a retracted shell taskbar qualifies.
    // The rest of its rectangle must be outside the playback monitor.
    static bool RetractedEdge(const RECT& output, const RECT& bar, POINT cursor)
    {
        RECT overlap{};
        if (!IntersectRect(&overlap,&output,&bar) || PtInRect(&overlap,cursor)) return false;
        const bool horizontal=overlap.left==output.left && overlap.right==output.right &&
            overlap.bottom-overlap.top<=4 && (bar.top<output.top || bar.bottom>output.bottom);
        const bool vertical=overlap.top==output.top && overlap.bottom==output.bottom &&
            overlap.right-overlap.left<=4 && (bar.left<output.left || bar.right>output.right);
        return horizontal || vertical;
    }

private:
    void ClearObservation()
    {
        composed=pending=false;
        attempts=0;
        screen=0;
    }
    uintptr_t chain=0, monitor=0;
    uint64_t generation=0, epoch=0, nextCheck=0, nextAttempt=0;
    int64_t screen=0;
    unsigned attempts=0;
    bool preferred = true;
    bool composed=false, pending=false;
};
