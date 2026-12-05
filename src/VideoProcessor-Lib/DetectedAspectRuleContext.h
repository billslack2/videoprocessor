#pragma once

#include "AspectRatioOsd.h"
#include <locale>
#include <sstream>
#include <string>

// UI-owned rule input. A busy read keeps only the same input context's
// accepted value. A completed unavailable read withdraws that value.
class DetectedAspectRuleContext
{
public:
    void Update(const std::string& context, bool completed,
        const DetectedPictureAspect& reading)
    {
        if (context != m_context)
        {
            m_context = context;
            m_available = false;
            m_ratio = 0.0;
        }
        if (!completed)
            return;
        m_available = reading.available && std::isfinite(reading.ratio) &&
            reading.ratio > 0.0;
        m_ratio = m_available ? reading.ratio : 0.0;
    }

    void Accept(const DetectedPictureAspect& reading)
    {
        Update(m_context, true, reading);
    }

    bool Lookup(const std::string& name, std::string& value) const
    {
        if (name == "detected_aspect_available")
        {
            value = m_available ? "true" : "false";
            return true;
        }
        if (name != "detected_aspect" || !m_available)
            return false;
        std::ostringstream text;
        text.imbue(std::locale::classic());
        text.precision(17);
        text << m_ratio;
        value = text.str();
        return true;
    }

private:
    std::string m_context;
    bool m_available = false;
    double m_ratio = 0.0;
};
