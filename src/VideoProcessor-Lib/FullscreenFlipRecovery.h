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

// Renew from live HDMI progress, independently of the optional display
// observer. Never poll the renderer from the fast UI timer.
class FullscreenEdgeWatch
{
public:
    static constexpr UINT IntervalMs = 15;

    // Explorer emits several events per Z-order change. Queue at most
    // one UI inspection and reject stale messages after disarming.
    class ReorderNotice
    {
    public:
        // The primary tray can show just before Explorer raises a
        // secondary tray. A notification only requests a stack check.
        static bool Relevant(DWORD event, HWND window, LONG object, LONG child,
                             HWND desktop, HWND primary, HWND tray)
        {
            if (!window || child) return false;
            if (event == EVENT_OBJECT_REORDER)
                return window == desktop && object == OBJID_CLIENT;
            return (event == EVENT_OBJECT_SHOW || event == EVENT_OBJECT_HIDE ||
                    event == EVENT_OBJECT_LOCATIONCHANGE) && object == OBJID_WINDOW &&
                   (window == primary || window == tray);
        }
        bool Queue(HWINEVENTHOOK current, HWINEVENTHOOK eventHook, HWND desktop,
                   HWND window, LONG object, LONG child, DWORD event=EVENT_OBJECT_REORDER,
                   HWND primary=nullptr, HWND tray=nullptr)
        {
            if (!current || current != eventHook || queued ||
                !Relevant(event, window, object, child, desktop, primary, tray)) return false;
            queued = current;
            return true;
        }
        bool Consume(HWINEVENTHOOK hook)
        {
            if (!hook || queued != hook) return false;
            queued = nullptr;
            return true;
        }
    private:
        HWINEVENTHOOK queued = nullptr;
    };

    static bool Eligible(bool playing, bool preferred, const wchar_t* selected,
        const wchar_t* actual, bool presented)
    {
        return playing && preferred && presented && selected && *selected && actual &&
            _wcsicmp(selected, actual) == 0;
    }

    // Keep the sample across a timer expiry so a stalled counter cannot
    // repeatedly re-arm the watch. A restarted counter must advance again.
    class Progress
    {
    public:
        bool Advanced(uint64_t frames)
        {
            const bool advanced = previous != 0 && frames > previous;
            previous = frames;
            return advanced;
        }
    private:
        uint64_t previous = 0;
    };

    static bool TaskbarClass(const wchar_t* name)
    {
        return name && (!wcscmp(name, L"Shell_TrayWnd") ||
                        !wcscmp(name, L"Shell_SecondaryTrayWnd"));
    }

    void Arm(HWND window, HMONITOR output, HWND bar, uint64_t now)
    {
        if (host != window || monitor != output || taskbar != bar) *this = {};
        host = window;
        monitor = output;
        taskbar = bar;
        expires = now + 1600; // Normal UI observations are one second apart.
    }

    bool Active(uint64_t now) const
    {
        return host && taskbar && monitor && now < expires;
    }

    // A cheap, bounded walk on the GUI thread. The full stack check must
    // still validate shell ownership, geometry, pointer and other windows.
    template<class Previous>
    bool Inspect(HWND target, uint64_t now, Previous previous)
    {
        if (!Active(now) || target != host) return false;
        // The tray normally sits just below VP, even with many hidden
        // windows above the host. Stop at VP in the common case. Reaching
        // the top is only a hint: the subsequent EnumWindows pass is the
        // authority and also rejects a stale handle or a racing reorder.
        HWND current = taskbar;
        for (unsigned i = 0; i < 128; ++i) {
            current = previous(current);
            if (current == host) {
                // The tray went back underneath VP. A subsequent rise is
                // a new incident, even within the previous 5s cooldown.
                nextCheck = retryFloor;
                return false;
            }
            if (!current) {
                if (now < nextCheck) return false;
                nextCheck = now + 250;
                return true;
            }
        }
        return false;
    }

    void Attempted(uint64_t now)
    {
        retryFloor = now + 250; // bound repeat actions during a reorder storm
        nextCheck = now + 5000; // unchanged obstruction: keep the old backoff
    }
    HWND Host() const { return host; }
    HWND Taskbar() const { return taskbar; }
    HMONITOR Monitor() const { return monitor; }

private:
    HWND host = nullptr;
    HWND taskbar = nullptr;
    HMONITOR monitor = nullptr;
    uint64_t nextCheck = 0, expires = 0, retryFloor = 0;
};
