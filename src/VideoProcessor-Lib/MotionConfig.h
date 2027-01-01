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
// The saved preset is inherited as before, but the direct choices belong
// only to the edited profile. Missing processing selector means legacy
// preset + optional per-field overrides.
constexpr const char* ProcessingKeys[]={"filmfi_processing","filmfi_cadence","filmfi_midpoint"};
inline bool ProcessingSetting(const std::string& key) {
    for(const auto* name:ProcessingKeys)if(key==name)return true;
    return false;
}
inline bool ProcessingCadence(const std::string& value) {
    return value=="film" || value=="60" || value=="30" || value=="20";
}
inline bool MidpointChoice(const std::string& value) {
    return value=="single" || value=="subframe" || value=="pan";
}
// Zero means use the default for this processing path. Choice indices are
// validated before use.
enum Control : size_t { Samples, Camera, Limit, Analysis, Retry, PanLimit, Spacing,
                        Sensitivity, Ghost, Graphics, ControlCount };
constexpr const char* AdvancedKeys[]={
    "filmfi_samples","filmfi_camera","filmfi_limit","filmfi_analysis","filmfi_retry",
    "filmfi_pan_limit","filmfi_spacing","filmfi_sensitivity","filmfi_ghost","filmfi_graphics"
};
static_assert(sizeof(AdvancedKeys)/sizeof(*AdvancedKeys)==ControlCount,"Missing FilmFI key");
constexpr const char* AdvancedChoices[ControlCount][4]={
    {"3","5"},{"off","on"},{"50","65"},{"480","720","960","adaptive"},{"off","on"},
    {"5","10","15"},{"8","16"},{"50","100","200"},{"low","normal","high"},{"low","normal","high","off"}
};
inline size_t ControlIndex(const std::string& key) {
    for(size_t i=0;i<ControlCount;++i)if(key==AdvancedKeys[i])return i;
    return ControlCount;
}
inline bool AdvancedSetting(const std::string& key) {return ControlIndex(key)!=ControlCount;}
inline int ChoiceIndex(size_t index,const std::string& value) {
    if(index>=ControlCount)return -1;
    if(value=="preset")return 0;
    for(int j=0;j<4 && AdvancedChoices[index][j];++j)
        if(value==AdvancedChoices[index][j])return j+1;
    return -1;
}
inline bool ValidAdvanced(const std::string& key,const std::string& value) {
    return ChoiceIndex(ControlIndex(key),value)>=0;
}
// Copied together by the temporal scheduler at a frame boundary.
struct AdvancedOverrides {
    std::array<unsigned char,ControlCount> choices{};
    bool direct=false;
    unsigned char operator[](size_t index) const {return choices[index];}
    unsigned char& operator[](size_t index) {return choices[index];}
    bool operator==(const AdvancedOverrides& other) const {
        return direct==other.direct && choices==other.choices;
    }
    bool operator!=(const AdvancedOverrides& other) const {return !(*this==other);}
};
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
    AdvancedOverrides advanced{};
    // A child reads the parent's saved preset, never its manual cadence.
    // This copy is used only while resolving a profile chain.
    struct Preset {
        bool sports=false;
        int fps=FilmFiSportsFpsDefault;
        std::string mode;
    } savedPreset;
    void BeginMotionProfile() {
        if(!savedPreset.mode.empty()) {
            filmFiSports=savedPreset.sports;
            filmFiSportsFps=savedPreset.fps;
            filmFiSportsMode=savedPreset.mode;
            savedPreset={};
        }
        advanced={};
    }
    bool DirectProcessing() const {return advanced.direct;}
    bool SetProcessing(const std::string& rate,const std::string& midpoint) {
        if(!ProcessingCadence(rate) || !MidpointChoice(midpoint))return false;
        if(savedPreset.mode.empty())savedPreset={filmFiSports,filmFiSportsFps,filmFiSportsMode};
        advanced.direct=true;
        filmFiSports=rate!="film";
        filmFiSportsFps=rate=="60"?60:rate=="20"?20:30;
        // A fixed, neutral base prevents any hidden native preset from
        // introducing camera weighting, a guard or a different blend limit.
        filmFiSportsMode="standard";
        if(rate=="30") {
            if(midpoint!="single")filmFiSportsMode=midpoint;
            else if(advanced[Analysis]==4)filmFiSportsMode="adaptive";
        }
        return true;
    }
    bool SetAdvanced(const std::string& key,const std::string& value) {
        const size_t i=ControlIndex(key);
        const int choice=ChoiceIndex(i,value);
        if(choice<0)return false;
        advanced[i]=static_cast<unsigned char>(choice);
        if(DirectProcessing() && i==Analysis && (Sports30("standard") || Sports30("adaptive")))
            filmFiSportsMode=choice==4?"adaptive":"standard";
        return true;
    }
    bool Sports30(const char* mode) const {
        return filmFi && filmFiSports && filmFiSportsFps==30 && filmFiSportsMode==mode;
    }
    bool FiveSamples() const {
        return Native60() && (advanced[Samples]?advanced[Samples]==2:
            filmFiSportsMode=="native_five" || filmFiSportsMode=="native_five_adaptive");
    }
    bool AdaptiveExposure() const {
        return Native60() && (advanced[Camera]?advanced[Camera]==2:
            filmFiSportsMode=="native_adaptive" || filmFiSportsMode=="native_five_adaptive");
    }
    bool GuardGraphics() const {
        if(!Native60())return false;
        if(FiveSamples() || AdaptiveExposure())return true;
        if(advanced[Graphics]==4)return false;
        return DirectProcessing()?advanced[Graphics]!=0:NativeVariant(filmFiSportsMode);
    }
    // Never raise the ceiling merely because camera weighting was toggled.
    bool BoostedLimit() const {
        return Native60() && (advanced[Limit]?advanced[Limit]==2:filmFiSportsMode=="native_ultra" ||
            filmFiSportsMode=="native_adaptive" || filmFiSportsMode=="native_five_adaptive");
    }
    float NativeSideWeight() const {
        return (filmFiStrength<0?0:filmFiStrength>100?100:filmFiStrength)*(BoostedLimit()?.00325f:.0025f);
    }
    unsigned AnalysisWidth() const {
        if(Sports30("adaptive") || (!filmFiSports && advanced[Analysis]==4))return 0;
        return advanced[Analysis]==1?480:advanced[Analysis]==3?960:720;
    }
    bool RetryFast() const {return AnalysisWidth()!=0 || advanced[Retry]!=1;}
    unsigned PanLimitBps() const {
        return Sports30("pan") && advanced[PanLimit]?advanced[PanLimit]*5u:15u;
    }
    unsigned ExposureSpacing() const {return Sports30("subframe") && advanced[Spacing]==2?16:8;}
    unsigned CameraSensitivity() const {
        if(!AdaptiveExposure())return 100;
        return advanced[Sensitivity]==1?50:advanced[Sensitivity]==3?200:100;
    }
    // Gain on RGB disagreement. A high graphics setting requires more
    // between-frame movement before permitting displaced samples.
    float GhostGain() const {
        return !Native60()?1.f:advanced[Ghost]==1?.75f:advanced[Ghost]==3?1.5f:1.f;
    }
    float GraphicsGain() const {
        return !GuardGraphics()?1.f:advanced[Graphics]==1?2.f:advanced[Graphics]==3?.5f:1.f;
    }
    std::string AdvancedValue(const std::string& key) const {
        switch(ControlIndex(key)) {
        case Samples:return FiveSamples()?"5":"3";
        case Camera:return AdaptiveExposure()?"on":"off";
        case Limit:return BoostedLimit()?"65":"50";
        case Analysis:return AnalysisWidth()?std::to_string(AnalysisWidth()):"adaptive";
        case Retry:return RetryFast()?"on":"off";
        case PanLimit:return std::to_string(PanLimitBps());
        case Spacing:return std::to_string(ExposureSpacing());
        case Sensitivity:return std::to_string(CameraSensitivity());
        case Ghost:return GhostGain()==1.f?"normal":GhostGain()<1.f?"low":"high";
        case Graphics:return !GuardGraphics()?"off":GraphicsGain()==1.f?"normal":GraphicsGain()>1.f?"low":"high";
        default:return {};
        }
    }
    std::string AdvancedFingerprint() const {
        if(!filmFi || advanced==AdvancedOverrides{})return {};
        Settings preset=*this;
        preset.advanced={};
        std::string result=DirectProcessing()?"|filmfi_processing=advanced":"";
        for(size_t i=0;i<ControlCount;++i)if(advanced[i]) {
            const auto value=AdvancedValue(AdvancedKeys[i]);
            if(value!=preset.AdvancedValue(AdvancedKeys[i]))
                result+="|"+std::string(AdvancedKeys[i])+"="+value;
        }
        return result;
    }
    std::string SportsEffect() const {
        if(Native60())return NativeVariant(filmFiSportsMode)?filmFiSportsMode:"native60";
        return filmFi && filmFiSports && filmFiSportsFps==30 && !NativeVariant(filmFiSportsMode) ?
            filmFiSportsMode : "standard";
    }
    std::string Fingerprint(bool includeAdvanced=true) const {
        return smoothMotion+"|"+mixer+"|"+deinterlace+"|"+algorithm+"|"+fieldOrder+"|"+cadence+"|"+(skipSpatial?"1":"0")+
            "|"+(filmFi?"1":"0")+"|"+std::to_string(filmFiStrength)+
            (filmFi?"|"+RefreshFingerprint():"")+
            (filmFi && filmFiSports?(Native60()?"|60|"+SportsEffect():filmFiSportsFps==20?"|sports20":"|sports|"+SportsEffect()):"")+(includeAdvanced?AdvancedFingerprint():"");
    }
};
inline bool SameNativeProcessingPath(const Settings& before,const Settings& after) {
    return before.Native60() && after.Native60() &&
        (before.DirectProcessing() || after.DirectProcessing());
}
inline void Read(const ConfigFile& config,const std::string& section,Settings& settings) {
    auto read=[&](const char* key,std::string& dst){std::string text;if(config.TryGetString(section,key,text))dst=ConfigFile::NormalizeName(text);};
    read("smooth_motion",settings.smoothMotion);read("frame_mixer",settings.mixer);
    // Read is also called for unrelated display rules. Only entering a
    // Motion profile resets its local overrides, including a child with none.
    const auto name=ConfigFile::NormalizeName(section);
    const bool profile=name=="vprenderer.motion" || name.find("vprenderer.motion.")==0;
    if(profile)settings.BeginMotionProfile();
    config.TryGetBool(section,"filmfi",settings.filmFi);
    config.TryGetBool(section,"filmfi_sports",settings.filmFiSports);
    std::string sportsFps;
    if(config.TryGetString(section,"filmfi_sports_fps",sportsFps))
        ParseFilmFiSportsFps(sportsFps,settings.filmFiSportsFps);
    std::string effect;
    if(config.TryGetString(section,"filmfi_sports_mode",effect) && SportsMode(ConfigFile::Trim(effect)))
        settings.filmFiSportsMode=ConfigFile::Trim(effect);
    std::string processing;
    if(profile)read("filmfi_processing",processing);
    if(processing!="preset") {
        for(const auto* key:AdvancedKeys) {
            std::string value;
            if(config.TryGetString(section,key,value))settings.SetAdvanced(key,ConfigFile::Trim(value));
        }
        if(processing=="advanced") {
            std::string rate="film",midpoint="single";
            read("filmfi_cadence",rate);
            read("filmfi_midpoint",midpoint);
            settings.SetProcessing(rate,midpoint);
        }
    }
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
