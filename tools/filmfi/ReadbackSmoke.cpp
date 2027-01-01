// Standalone x64 smoke test. No swapchain, application renderer or video input.
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <atlbase.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>
#include <vprenderer/RenderedOutputReadback.h>
#pragma comment(lib, "d3d11.lib")

namespace {
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
constexpr UINT width = 257, height = 37, pitch = width * sizeof(uint32_t);

void check(bool ok, const char* failure) {
    if (!ok) throw std::runtime_error(failure);
}

std::vector<uint32_t> gradient(unsigned seed) {
    std::vector<uint32_t> v(width * height);
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            const unsigned i = y * width + x;
            const unsigned r = (i + seed) & 1023u;
            const unsigned g = (x * 37u + y * 271u + seed) & 1023u;
            const unsigned b = (1023u - i - seed) & 1023u;
            v[i] = r | (g << 10) | (b << 20) | (((x + y + seed) & 3u) << 30);
        }
        v[y * width] = 0xc0000000u | (y << 10) | (seed & 1023u);
        v[(y + 1) * width - 1] = 0x3ff003ffu | ((1023u - y) << 10);
    }
    return v;
}

template<class Ready>
void pump(RenderedOutputReadback& readback, ID3D11DeviceContext* context, Ready ready) {
    const auto deadline = Clock::now() + std::chrono::seconds(5);
    for (;;) {
        readback.Poll(context);
        if (ready()) return;
        check(Clock::now() < deadline, "timed out polling for readback or retry");
        Sleep(1);
    }
}
}

int main() try {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        nullptr, 0, D3D11_SDK_VERSION, device.GetAddressOf(), nullptr,
        context.GetAddressOf())), "hardware D3D11CreateDevice failed");
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> surface;
    check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, surface.GetAddressOf())),
        "R10 texture creation failed");
    const auto first = gradient(0), second = gradient(793);
    auto upload = [&](const std::vector<uint32_t>& pixels) {
        context->UpdateSubresource(surface.Get(), 0, nullptr, pixels.data(), pitch, 0);
    };
    const DWORD renderThread = GetCurrentThreadId();
    std::atomic<unsigned> calls{0};
    std::atomic<bool> entered{false}, release{false}, mismatch{false}, timedOut{false};
    RenderedOutputReadback readback;
    check(readback.Request() && readback.Queued() && !readback.Request(), "duplicate accepted");
    readback.Reject("intentional smoke rejection");
    check(!readback.Queued() && readback.Request(), "retry after rejection failed");
    upload(first);
    check(readback.Issue(context.Get(), surface.Get(), 101, [&](std::vector<uint32_t>&& v) {
        if (GetCurrentThreadId() == renderThread || v != first) mismatch = true;
        ++calls;
        entered = true;
        const auto deadline = Clock::now() + std::chrono::seconds(5);
        while (!release.load() && Clock::now() < deadline) Sleep(1);
        if (!release.load()) timedOut = true;
    }), "first issue failed");
    upload(second); // Reuse the original immediately. Only the pre-overwrite copy is valid.
    context->Flush();
    check(!readback.Queued() && !readback.Request(), "request accepted during GPU copy");
    pump(readback, context.Get(), [&] { return entered.load(); });
    const auto begin = Clock::now();
    for (unsigned i = 0; i < 32; ++i) {
        readback.Poll(context.Get());
        check(!readback.Request(), "request accepted during stalled write");
    }
    const double pollMs = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
    release = true;
    pump(readback, context.Get(), [&] { return readback.Request(); });
    check(!timedOut && pollMs < 250.0, "render thread waited on stalled writer");
    check(!mismatch && calls == 1, "wrong first pixels, thread or writer count");
    check(readback.Issue(context.Get(), surface.Get(), 102, [&](std::vector<uint32_t>&& v) {
        if (GetCurrentThreadId() == renderThread || v != second) mismatch = true;
        ++calls;
    }), "second issue failed");
    upload(first);
    context->Flush();
    pump(readback, context.Get(), [&] { return readback.Request(); });
    check(!mismatch && calls == 2, "wrong second pixels, thread or writer count");
    check(readback.Issue(context.Get(), surface.Get(), 103, [&](std::vector<uint32_t>&& v) {
        if (v != first) mismatch = true;
        ++calls;
    }), "pending issue failed");
    context->Flush();
    readback.Stop(); // No further Poll is possible once the renderer retires.
    readback.Stop();
    check(!readback.Queued() && !mismatch && (calls == 2 || calls == 3),
        "shutdown failed to cancel or drain the pending copy cleanly");
    const unsigned beforeRestart = calls.load();
    RenderedOutputReadback fresh;
    check(fresh.Request() && fresh.Issue(context.Get(), surface.Get(), 104,
        [&](std::vector<uint32_t>&& v) {
            if (GetCurrentThreadId() == renderThread || v != first) mismatch = true;
            ++calls;
        }), "request after retirement failed");
    context->Flush();
    pump(fresh, context.Get(), [&] { return fresh.Request(); });
    fresh.Reject("end of smoke test");
    fresh.Stop();
    check(!mismatch && calls == beforeRestart + 1, "retry after retirement corrupted output");
    std::printf("PASS %ux%u R10 row_bytes=%u exact=3 busy_polls=32 poll_ms=%.3f pending=%s\n",
        width, height, pitch, pollMs, beforeRestart == 2 ? "cancelled" : "drained");
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "FAIL %s\n", e.what());
    return 1;
}
