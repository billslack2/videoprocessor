#pragma once

#include <DebugLog.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <thread>
#include <utility>
#include <vector>

// One optional snapshot. Request is the UI entry point. Issue, Poll, Reject
// and Stop are serialized by the graphics owner. Only that owner touches D3D.
// A writer receives tightly packed pixels and owns its frame metadata by value.
class RenderedOutputReadback
{
    using Clock = std::chrono::steady_clock;
    using Writer = std::function<void(std::vector<uint32_t>&&)>;
    enum class Phase { Idle, Queued, Copying, Reading, Writing, Finished, Stopped };

public:
    RenderedOutputReadback() = default;
    RenderedOutputReadback(const RenderedOutputReadback&) = delete;
    RenderedOutputReadback& operator=(const RenderedOutputReadback&) = delete;
    ~RenderedOutputReadback() { Stop(); }

    bool Idle() const noexcept { return phase.load(std::memory_order_acquire) == Phase::Idle; }
    bool Queued() const noexcept { return phase.load(std::memory_order_acquire) == Phase::Queued; }

    bool Request() noexcept
    {
        auto expected = Phase::Idle;
        return phase.compare_exchange_strong(expected, Phase::Queued, std::memory_order_acq_rel);
    }

    void Reject(const char* reason) noexcept
    {
        auto expected = Phase::Queued;
        if (phase.compare_exchange_strong(expected, Phase::Idle, std::memory_order_acq_rel))
            DebugLog::Log("Rendered-output readback rejected: reason=%s", reason ? reason : "unspecified");
    }

    bool Issue(ID3D11DeviceContext* context, ID3D11Texture2D* exactBackbuffer,
        uint64_t source, Writer writer, Clock::time_point requested = Clock::now()) noexcept
    {
        if (!Queued()) {
            DebugLog::Log("Rendered-output readback skipped: reason=no-queued-request source=%llu",
                static_cast<unsigned long long>(source));
            return false;
        }
        started = requested;
        sequence = source;
        if (!context || !exactBackbuffer || !writer || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
            return Fail("invalid-arguments", E_INVALIDARG);
        D3D11_TEXTURE2D_DESC desc{};
        exactBackbuffer->GetDesc(&desc);
        if (desc.Format != DXGI_FORMAT_R10G10B10A2_UNORM || desc.SampleDesc.Count != 1 ||
            desc.MipLevels != 1 || desc.ArraySize != 1 || !desc.Width || !desc.Height)
            return Fail("unsupported-backbuffer", E_INVALIDARG);

        Microsoft::WRL::ComPtr<ID3D11Device> device, textureDevice;
        context->GetDevice(device.GetAddressOf());
        exactBackbuffer->GetDevice(textureDevice.GetAddressOf());
        if (!device || device.Get() != textureDevice.Get())
            return Fail("device-mismatch", E_INVALIDARG);

        if (owner.Get() != context || width != desc.Width || height != desc.Height || !staging || !complete) {
            ReleaseResources();
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            desc.MiscFlags = 0;
            HRESULT hr = device->CreateTexture2D(&desc, nullptr, staging.GetAddressOf());
            if (FAILED(hr)) return Fail("create-staging", hr);
            const D3D11_QUERY_DESC query{D3D11_QUERY_EVENT, 0};
            hr = device->CreateQuery(&query, complete.GetAddressOf());
            if (FAILED(hr)) return Fail("create-query", hr);
            owner = context;
            width = desc.Width;
            height = desc.Height;
        }

        write = std::move(writer);
        context->CopyResource(staging.Get(), exactBackbuffer);
        context->End(complete.Get());
        issueMs = Elapsed(started);
        pollPeakMs = 0;
        phase.store(Phase::Copying, std::memory_order_release);
        return true;
    }

    // One probe per frame after presentation. Neither a flush nor a wait is
    // required for progress. Never reuse mapped storage while the worker reads.
    void Poll(ID3D11DeviceContext* context) noexcept
    {
        const auto state = phase.load(std::memory_order_acquire);
        if (state == Phase::Writing || state == Phase::Finished) {
            if (mapped.pData) {
                const auto begin = Clock::now();
                Unmap();
                const auto elapsed = Elapsed(begin);
                if (elapsed > pollPeakMs) pollPeakMs = elapsed;
            }
            if (state == Phase::Finished) {
                DebugLog::Log("Rendered-output readback finished: source=%llu issue_ms=%.3f poll_peak_ms=%.3f "
                    "ready_ms=%.3f row_copy_ms=%.3f total_ms=%.3f",
                    static_cast<unsigned long long>(sequence), issueMs, pollPeakMs, readyMs, copyMs, Elapsed(started));
                phase.store(Phase::Idle, std::memory_order_release);
            }
            return;
        }
        if (state != Phase::Copying) return;
        if (!context || owner.Get() != context) {
            Fail("context-changed", E_INVALIDARG);
            return;
        }
        const auto begin = Clock::now();
        HRESULT hr = context->GetData(complete.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (hr == S_OK) {
            D3D11_MAPPED_SUBRESOURCE view{};
            hr = context->Map(staging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &view);
            if (hr == S_OK) {
                mapped = view;
                if (!mapped.pData || mapped.RowPitch < width * sizeof(uint32_t)) {
                    context->Unmap(staging.Get(), 0);
                    mapped = {};
                    Fail("invalid-mapping", E_FAIL);
                    return;
                }
                if (!StartWorker()) {
                    Fail("start-worker", E_FAIL);
                    return;
                }
                readyMs = Elapsed(started);
                phase.store(Phase::Reading, std::memory_order_release);
                if (!SetEvent(wake)) {
                    Fail("wake-worker", HRESULT_FROM_WIN32(GetLastError()));
                    return;
                }
            }
        }
        const auto elapsed = Elapsed(begin);
        if (elapsed > pollPeakMs) pollPeakMs = elapsed;
        if (hr == S_FALSE || hr == DXGI_ERROR_WAS_STILL_DRAWING) {
            if (begin - started > std::chrono::seconds(2)) Fail("gpu-timeout", DXGI_ERROR_WAIT_TIMEOUT);
        } else if (hr != S_OK) {
            Fail("query-or-map", hr);
        }
    }

    // Terminal, after rendering stops and before the device is torn down.
    void Stop() noexcept
    {
        if (phase.load(std::memory_order_acquire) == Phase::Stopped) return;
        quitting.store(true, std::memory_order_release);
        if (wake) SetEvent(wake);
        if (worker.joinable()) worker.join();
        if (wake) CloseHandle(wake);
        wake = nullptr;
        const auto prior = phase.exchange(Phase::Stopped, std::memory_order_acq_rel);
        if (prior != Phase::Idle && prior != Phase::Finished)
            DebugLog::Log("Rendered-output readback dropped: reason=retirement source=%llu phase=%u",
                static_cast<unsigned long long>(prior == Phase::Queued ? 0 : sequence), unsigned(prior));
        write = nullptr;
        ReleaseResources();
    }

private:
    static double Elapsed(Clock::time_point start) noexcept
    {
        return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    }

    void Unmap() noexcept
    {
        if (mapped.pData) owner->Unmap(staging.Get(), 0);
        mapped = {};
    }

    void ReleaseResources() noexcept
    {
        Unmap();
        complete.Reset();
        staging.Reset();
        owner.Reset();
    }

    bool Fail(const char* reason, HRESULT hr) noexcept
    {
        DebugLog::Log("Rendered-output readback failed: source=%llu reason=%s hr=0x%08lX",
            static_cast<unsigned long long>(sequence), reason, static_cast<unsigned long>(hr));
        write = nullptr;
        ReleaseResources();
        phase.store(Phase::Idle, std::memory_order_release);
        return false;
    }

    bool StartWorker() noexcept
    {
        if (worker.joinable()) return true;
        wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!wake) return false;
        try {
            worker = std::thread(&RenderedOutputReadback::Run, this);
        } catch (...) {
            CloseHandle(wake);
            wake = nullptr;
            return false;
        }
        return true;
    }

    void Run() noexcept
    {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        while (WaitForSingleObject(wake, INFINITE) == WAIT_OBJECT_0) {
            if (quitting.load(std::memory_order_acquire)) return;
            if (phase.load(std::memory_order_acquire) != Phase::Reading) continue;
            const auto begin = Clock::now();
            copyMs = 0;
            try {
                std::vector<uint32_t> pixels(size_t(width) * height);
                const auto* data = static_cast<const uint8_t*>(mapped.pData);
                for (UINT y = 0; y < height; ++y)
                    std::memcpy(pixels.data() + size_t(y) * width,
                        data + size_t(y) * mapped.RowPitch, size_t(width) * sizeof(uint32_t));
                copyMs = Elapsed(begin);
                // From here on the graphics owner can safely unmap, even when
                // image encoding and disk writes span many presentations.
                phase.store(Phase::Writing, std::memory_order_release);
                write(std::move(pixels));
            } catch (...) {
                DebugLog::Log("Rendered-output readback failed: source=%llu reason=worker-exception",
                    static_cast<unsigned long long>(sequence));
            }
            write = nullptr;
            phase.store(Phase::Finished, std::memory_order_release);
        }
    }

    std::atomic<Phase> phase{Phase::Idle};
    std::atomic<bool> quitting{false};
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> owner;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    Microsoft::WRL::ComPtr<ID3D11Query> complete;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    UINT width = 0, height = 0;
    uint64_t sequence = 0;
    Writer write;
    HANDLE wake = nullptr;
    std::thread worker;
    Clock::time_point started{};
    double issueMs = 0, pollPeakMs = 0, readyMs = 0, copyMs = 0;
};
