#pragma once
#include <windows.h>

// Owned by one fullscreen host on the GUI thread. A shell failure must never
// prevent playback. Only undo a registration that actually succeeded.
class FullscreenShellRegistration
{
public:
    template<class Mark>
    void Attach(HWND host, bool directShow, bool windowedFullscreen, Mark mark)
    {
        if (registered || !host || directShow || windowedFullscreen) return;
        if (SUCCEEDED(mark(host, true))) registered = host;
    }

    template<class Mark>
    void Detach(Mark mark)
    {
        if (!registered) return;
        const HWND host = registered;
        registered = nullptr;
        mark(host, false);
    }

private:
    HWND registered = nullptr;
};
