#pragma once
#include "AspectRatioOsd.h"
#include <functional>
#include <mutex>

// Single latest-value slot. Producers never wait for the UI, and queued
// notifications contain no pointers to renderer-owned memory.
class DetectedAspectNotification
{
public:
    template <typename Wake>
    bool Publish(const DetectedPictureAspect& reading, uint32_t generation, Wake wake)
    {
        std::unique_lock<std::mutex> lock(m_mutex, std::try_to_lock);
        if (!lock.owns_lock())
            return false;
        if (generation < m_generation)
            return true;
        m_reading = reading;
        m_generation = generation;
        if (!m_pending)
        {
            if (!wake())
                return false;
            m_pending = true;
        }
        return true;
    }
    bool Take(DetectedPictureAspect& reading, uint32_t& generation)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_pending)
            return false;
        reading = m_reading;
        generation = m_generation;
        m_pending = false;
        return true;
    }
private:
    std::mutex m_mutex;
    DetectedPictureAspect m_reading;
    uint32_t m_generation = 0;
    bool m_pending = false;
};

// Used on the detector/render owner only. Publication-generation churn with
// the same accepted ratio produces no additional application work.
class DetectedAspectPublisher
{
public:
    std::function<bool(const DetectedPictureAspect&)> sink;
    void Notify(const DetectedPictureAspect& reading)
    {
        if (!sink || (m_sent && reading.sourceGeneration == m_last.sourceGeneration &&
            reading.available == m_last.available &&
            (!reading.available || reading.ratio == m_last.ratio)))
            return;
        if (sink(reading))
        {
            m_last = reading;
            m_sent = true;
        }
    }
private:
    bool m_sent = false;
    DetectedPictureAspect m_last;
};
