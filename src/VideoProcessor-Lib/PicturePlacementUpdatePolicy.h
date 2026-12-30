#pragma once
#include "ConfigFile.h"
#include "MotionConfig.h"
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
// except the specified controls. Length prefixes avoid delimiter ambiguity.
// Keep section order because default profiles use it.
template<class Skip>
inline std::string FilteredProfileContract(const ConfigFile& config,Skip skip)
{
    std::ostringstream out;
    for (const auto& section : config.GetSectionNames()) {
        out << 'S' << section.size() << ':' << section;
        const auto* values=config.GetSectionValues(section);
        if (!values) continue;
        for (const auto& value : *values) {
            if (skip(section,value.first)) continue;
            out << 'K' << value.first.size() << ':' << value.first << value.second.size() << ':' << value.second;
        }
        out << 'E';
    }
    return out.str();
}

inline std::string PicturePlacementConfigurationContract(const ConfigFile& config)
{
    return FilteredProfileContract(config,[](const std::string& section,const std::string& key) {
        return (section=="vprenderer.viewport" || section.find("vprenderer.viewport.")==0) &&
            (key=="picture_alignment_mode" || key=="screen_edge_padding");
    });
}

inline std::string FilmFiProcessingContract(const ConfigFile& config)
{
    return FilteredProfileContract(config,[](const std::string& section,const std::string& key) {
        return (section=="vprenderer.motion" || section.find("vprenderer.motion.")==0) &&
            (MotionConfig::AdvancedSetting(key) || MotionConfig::ProcessingSetting(key));
    });
}

template<class Settings, class Fingerprint>
bool IsFilmFiProcessingOnlyUpdate(const Settings& current, const Settings& next,
    Fingerprint fingerprint)
{
    if (current.motion.advanced==next.motion.advanced &&
        current.configurationIdentity==next.configurationIdentity) return false;
    if (current.processingContract!=next.processingContract) return false;
    if(current.motion.filmFiSports!=next.motion.filmFiSports ||
       (current.motion.filmFiSports && current.motion.filmFiSportsFps!=next.motion.filmFiSportsFps))
        return false;
    auto normalized=next;
    // All native variants consume the same centered source sequence. Only
    // this case may also replace a preset-specific effect with direct controls.
    if(MotionConfig::SameNativeProcessingPath(current.motion,next.motion))
        normalized.motion.filmFiSportsMode=current.motion.filmFiSportsMode;
    normalized.motion.advanced=current.motion.advanced;
    normalized.configurationIdentity=current.configurationIdentity;
    return fingerprint(current)==fingerprint(normalized);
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
