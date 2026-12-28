#pragma once
#include "ConfigFile.h"
#include "DisplayRefreshRatePolicy.h"
#include <array>
#include <string>
#include <cmath>
#include <cstdlib>
#include <cctype>
namespace MotionConfig {
constexpr int FilmFiStrengthStep=5;
constexpr int FilmFiStrengthDefault=60;
constexpr int FilmFiSportsFpsDefault=30;
inline bool ParseFilmFiSportsFps(const std::string& value,int& fps) {
    const auto text=ConfigFile::Trim(value);
    if(text!="20" && text!="30" && text!="60")return false;
    fps=text=="60"?60:text=="20"?20:30;
    return true;
}
inline bool NativeVariant(const std::string& value) {
    return value=="native_ultra" || value=="native_five" ||
           value=="native_adaptive" || value=="native_five_adaptive";
}
inline bool SportsMode(const std::string& value) {
    if(NativeVariant(value))return true;
    return value=="standard" || value=="subframe" || value=="pan" || value=="adaptive";
}
inline bool SportsRate(double hz) {
    return hz>=59.8 && hz<=60.2;
}
inline bool ParseFilmFiStrength(const std::string& value,int& strength) {
    const auto text=ConfigFile::Trim(value);
    char* end=nullptr;
    const long parsed=std::strtol(text.c_str(),&end,10);
    if(end!=text.c_str()+text.size() || parsed<FilmFiStrengthStep || parsed>100 ||
        parsed%FilmFiStrengthStep!=0)return false;
    strength=static_cast<int>(parsed);
    return true;
}
inline bool ParseFilmFiRefreshRate(const std::string& value,std::string& rate) {
    // NormalizeName strips leading '-' and '/', which are invalid here.
    auto text=ConfigFile::Trim(value);
    for(char& c:text)c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if(text!="best" && text!="prefer_2x" && text!="advanced" && text!="59.94" && text!="60")return false;
    rate=text;
    return true;
}
constexpr const char* FilmFiInputKeys[FilmFiInputCount]={"23976","24","25","2997","30"};
inline std::string FilmFiModeKey(size_t index) {
    return std::string(index%2 ? "filmfi_fallback_" : "filmfi_preferred_")+FilmFiInputKeys[index/2];
}
inline bool FilmFiModeSetting(const std::string& key) {
    if (key.compare(0,7,"filmfi_")!=0) return false;
    for(size_t i=0;i<2*FilmFiInputCount;++i) if(key==FilmFiModeKey(i))return true;
    return false;
}
inline bool ParseFilmFiMode(const std::string& text,DisplayOutputMode& mode) {
    if(ConfigFile::Trim(text)=="auto") { mode={};return true; }
    DisplayOutputMode parsed;
    std::string error;
    if(!ParseDisplayOutputMode(text,parsed,error) || !FilmFiCompatibleMode(parsed))return false;
    mode=parsed;
    return true;
}
struct Settings {
    std::string smoothMotion="off", mixer="oversample", deinterlace="auto";
    std::string algorithm="bwdif", fieldOrder="auto", cadence="field";
    bool skipSpatial=false;
    bool filmFi=false;
    int filmFiStrength=FilmFiStrengthDefault;
    std::string filmFiRefreshRate="best";
    std::array<DisplayOutputMode,2*FilmFiInputCount> filmFiModes{};
    FilmFiRefreshRequest FilmRequest(DisplayRefreshRational input) const {
        if(filmFiRefreshRate=="prefer_2x")return FilmFiRefreshMode::PreferDouble;
        FilmFiRefreshRequest request=FilmFiRefreshMode::Best;
        const auto row=FilmFiInputIndex(input);
        if(filmFiRefreshRate=="advanced" && row<FilmFiInputCount && filmFiModes[2*row].width) {
            request.mode=FilmFiRefreshMode::Advanced;
            request.preferred=filmFiModes[2*row];
            request.fallback=filmFiModes[2*row+1];
        }
        return request;
    }
    std::string RefreshFingerprint() const {
        std::string result=filmFiRefreshRate;
        if(!filmFiSports && filmFiRefreshRate=="advanced")
            for(const auto& mode:filmFiModes)result+=mode.width?"|"+FormatDisplayOutputMode(mode):"|";
        return result;
    }
    bool filmFiSports=false;
    int filmFiSportsFps=FilmFiSportsFpsDefault;
    std::string filmFiSportsMode="standard";
    bool Native60() const {return filmFi && filmFiSports && filmFiSportsFps==60;}
    bool FiveSamples() const {
        return Native60() && (filmFiSportsMode=="native_five" || filmFiSportsMode=="native_five_adaptive");
    }
    bool AdaptiveExposure() const {
        return Native60() && (filmFiSportsMode=="native_adaptive" || filmFiSportsMode=="native_five_adaptive");
    }
    // Total budget for one side. A five-sample pair splits this equally.
    float NativeSideWeight() const {
        const bool boost=AdaptiveExposure() || (Native60() && filmFiSportsMode=="native_ultra");
        return (filmFiStrength<0?0:filmFiStrength>100?100:filmFiStrength)*(boost?.00325f:.0025f);
    }
    std::string SportsEffect() const {
        if(Native60())return NativeVariant(filmFiSportsMode)?filmFiSportsMode:"native60";
        return filmFi && filmFiSports && filmFiSportsFps==30 && !NativeVariant(filmFiSportsMode) ?
            filmFiSportsMode : "standard";
    }
    std::string Fingerprint() const {
        return smoothMotion+"|"+mixer+"|"+deinterlace+"|"+algorithm+"|"+fieldOrder+"|"+cadence+"|"+(skipSpatial?"1":"0")+
            "|"+(filmFi?"1":"0")+"|"+std::to_string(filmFiStrength)+
            (filmFi?"|"+RefreshFingerprint():"")+
            (filmFi && filmFiSports?(Native60()?"|60|"+SportsEffect():filmFiSportsFps==20?"|sports20":"|sports|"+SportsEffect()):"");
    }
};
inline void Read(const ConfigFile& config,const std::string& section,Settings& settings) {
    auto read=[&](const char* key,std::string& dst){std::string text;if(config.TryGetString(section,key,text))dst=ConfigFile::NormalizeName(text);};
    read("smooth_motion",settings.smoothMotion);read("frame_mixer",settings.mixer);
    config.TryGetBool(section,"filmfi",settings.filmFi);
    config.TryGetBool(section,"filmfi_sports",settings.filmFiSports);
    std::string sportsFps;
    if(config.TryGetString(section,"filmfi_sports_fps",sportsFps))
        ParseFilmFiSportsFps(sportsFps,settings.filmFiSportsFps);
    std::string effect;
    if(config.TryGetString(section,"filmfi_sports_mode",effect) && SportsMode(ConfigFile::Trim(effect)))
        settings.filmFiSportsMode=ConfigFile::Trim(effect);
    std::string strength;
    if(config.TryGetString(section,"filmfi_strength",strength))
        ParseFilmFiStrength(strength,settings.filmFiStrength);
    std::string rate;
    if(config.TryGetString(section,"filmfi_refresh_rate",rate))
        ParseFilmFiRefreshRate(rate,settings.filmFiRefreshRate);
    for(size_t i=0;i<settings.filmFiModes.size();++i)
        if(config.TryGetString(section,FilmFiModeKey(i),rate))
            ParseFilmFiMode(rate,settings.filmFiModes[i]);
    read("deinterlace",settings.deinterlace);read("deinterlace_algorithm",settings.algorithm);
    read("field_order",settings.fieldOrder);read("deinterlace_cadence",settings.cadence);
    config.TryGetBool(section,"deinterlace_skip_spatial",settings.skipSpatial);
}
inline bool Mix(const Settings& settings,double sourceHz,double displayHz) {
    if(settings.smoothMotion=="off"||!std::isfinite(sourceHz)||!std::isfinite(displayHz)||sourceHz<=0||displayHz<=0)return false;
    if(settings.smoothMotion=="always")return true;
    const double ratio=displayHz/sourceHz;
    return std::abs(ratio-std::round(ratio))>0.002 || ratio<0.998;
}
}
