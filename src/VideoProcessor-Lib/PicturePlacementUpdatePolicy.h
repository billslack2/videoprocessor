#pragma once
#include "ConfigFile.h"
#include <sstream>
#include <map>

// The shader intent has its own render-thread mailbox. A committed NLS
// selection by itself must not manufacture a new viewport epoch.
inline bool IsNlsSelectionOnlyUpdate(
    const std::map<std::string,std::string>& current,
    const std::map<std::string,std::string>& next)
{
    const auto before=current.find("nls"), after=next.find("nls");
    if (before==current.end() || after==next.end() || before->second==after->second ||
        current.size()!=next.size()) return false;
    auto other=next.begin();
    for (const auto& selection:current) {
        if (selection.first!=other->first ||
            (selection.first!="nls" && selection.second!=other->second)) return false;
        ++other;
    }
    return true;
}

// Compare all parsed configuration, including unmodeled detector/shader keys,
// except the two destination-only Screen controls. Length prefixes avoid
// delimiter ambiguity; retain section order because default profiles use it.
inline std::string PicturePlacementConfigurationContract(const ConfigFile& config)
{
    std::ostringstream out;
    for (const auto& section : config.GetSectionNames()) {
        out << 'S' << section.size() << ':' << section;
        const auto* values=config.GetSectionValues(section);
        if (!values) continue;
        const bool screen=section=="vprenderer.viewport" || section.find("vprenderer.viewport.")==0;
        for (const auto& value : *values) {
            if (screen && (value.first=="picture_alignment_mode" || value.first=="screen_edge_padding")) continue;
            out << 'K' << value.first.size() << ':' << value.first << value.second.size() << ':' << value.second;
        }
        out << 'E';
    }
    return out.str();
}

template<class Settings, class Fingerprint>
bool IsPicturePlacementOnlyUpdate(const Settings& current, const Settings& next,
    Fingerprint fingerprint)
{
    if (current.autoPictureAlignment==next.autoPictureAlignment &&
        current.screenEdgePadding==next.screenEdgePadding) return false;
    if (current.placementConfigurationContract!=next.placementConfigurationContract) return false;
    auto normalized=next;
    normalized.autoPictureAlignment=current.autoPictureAlignment;
    // Raster padding is part of the existing viewport layout and uses its update path.
    if (next.autoPictureAlignment) normalized.screenEdgePadding=current.screenEdgePadding;
    normalized.configurationIdentity=current.configurationIdentity;
    return fingerprint(current)==fingerprint(normalized);
}
