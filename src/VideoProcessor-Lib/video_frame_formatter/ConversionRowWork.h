#pragma once

#include <Windows.h>
#include <array>
#include <cstdint>

// One formatter dispatches one frame at a time. Each item owns a distinct range
// of rows (or row pairs). The delivery thread finishes the remaining range.
template<uint32_t MaxHelpers>
class ConversionRowWork
{
public:
    ConversionRowWork()
    {
        for (Job& job : jobs) {
            job.work = CreateThreadpoolWork(Execute, &job, nullptr);
            if (!job.work) break;
            ++available;
        }
    }
    ConversionRowWork(const ConversionRowWork&) = delete;
    ConversionRowWork& operator=(const ConversionRowWork&) = delete;
    ~ConversionRowWork()
    {
        for (uint32_t i = 0; i < available; ++i)
            CloseThreadpoolWork(jobs[i].work);
    }

    uint32_t HelperCount() const noexcept { return available; }

    template<typename Convert>
    void Run(uint32_t groups, bool parallel, const Convert& convert)
    {
        const uint32_t band = groups / (available + 1);
        if (!parallel || !available || !band) {
            convert(0, groups);
            return;
        }

        uint32_t first = 0;
        for (uint32_t i = 0; i < available; ++i) {
            Job& job = jobs[i];
            job.convert = [](const void* context, uint32_t start, uint32_t count) {
                (*static_cast<const Convert*>(context))(start, count);
            };
            job.context = &convert;
            job.first = first;
            job.count = band;
            first += band;
            SubmitThreadpoolWork(job.work);
        }
        convert(first, groups - first);
        // The frame and its buffers can be released as soon as Run returns.
        for (uint32_t i = 0; i < available; ++i)
            WaitForThreadpoolWorkCallbacks(jobs[i].work, FALSE);
    }

private:
    struct Job {
        PTP_WORK work = nullptr;
        void (*convert)(const void*, uint32_t, uint32_t) = nullptr;
        const void* context = nullptr;
        uint32_t first = 0;
        uint32_t count = 0;
    };
    static void CALLBACK Execute(PTP_CALLBACK_INSTANCE, void* context, PTP_WORK)
    {
        const Job& job = *static_cast<const Job*>(context);
        job.convert(job.context, job.first, job.count);
    }
    std::array<Job, MaxHelpers> jobs{};
    uint32_t available = 0;
};
