#pragma once
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cmath>
#include <string>
#include "MotionConfig.h"

// One non-blocking publisher per VP renderer. Formatting, RPC and polling
// are entirely on the reader side. A stalled or stopped player expires.
namespace MotionPlaybackStatus {
enum class Path : unsigned { Off, Bypass, Smooth, SmoothFallback, FilmOriginal, FilmGenerated, ProviderUnavailable };
enum class Effect : unsigned { Film, Sports20, Sports30, Native, Ultra, Five, Adaptive, FiveAdaptive, Pan, Subframe, SportsAdaptive,
                               DirectFilm, Direct60, Direct30, Direct20 };
struct Sample {
    uint64_t tick=0;
    Path path=Path::Off;
    Effect effect=Effect::Film;
    unsigned strength=0;
    double inputHz=0, displayHz=0;
};
inline Effect SelectedEffect(const MotionConfig::Settings& m) {
    if(m.DirectProcessing()) {
        if(!m.filmFiSports)return Effect::DirectFilm;
        return m.filmFiSportsFps==60?Effect::Direct60:m.filmFiSportsFps==20?Effect::Direct20:Effect::Direct30;
    }
    if(!m.filmFiSports)return Effect::Film;
    if(m.filmFiSportsFps==20)return Effect::Sports20;
    if(m.filmFiSportsFps==30) {
        if(m.filmFiSportsMode=="pan")return Effect::Pan;
        if(m.filmFiSportsMode=="adaptive")return Effect::SportsAdaptive;
        if(m.filmFiSportsMode=="subframe")return Effect::Subframe;
        return Effect::Sports30;
    }
    if(m.FiveSamples())return m.AdaptiveExposure()?Effect::FiveAdaptive:Effect::Five;
    if(m.AdaptiveExposure())return Effect::Adaptive;
    return m.filmFiSportsMode=="native_ultra"?Effect::Ultra:Effect::Native;
}
inline const char* Name(Effect effect) {
    switch(effect) {
    case Effect::DirectFilm:return "Advanced (film)";
    case Effect::Direct60:return "Advanced (60 fps)";
    case Effect::Direct30:return "Advanced (30 fps)";
    case Effect::Direct20:return "Advanced (20 fps)";
    case Effect::Sports20:return "Sports 20";
    case Effect::Sports30:return "Sports 30";
    case Effect::Pan:return "Sports 30 Pan Smooth";
    case Effect::Subframe:return "Sports 30 Subframe";
    case Effect::SportsAdaptive:return "Sports 30 Adaptive";
    case Effect::Native:return "Native 60";
    case Effect::Ultra:return "Native 60 Ultra";
    case Effect::Five:return "Native 60 Five-Sample";
    case Effect::Adaptive:return "Native 60 Adaptive";
    case Effect::FiveAdaptive:return "Native 60 Five-Sample Adaptive";
    default:return "Film";
    }
}
inline std::string Rate(double hz) {
    if(!std::isfinite(hz) || hz<=0. || hz>1000.)return "?";
    char buf[32];
    std::snprintf(buf,sizeof(buf),"%.3f",hz);
    std::string value(buf);
    while(value.back()=='0')value.pop_back();
    if(value.back()=='.')value.pop_back();
    return value;
}
inline std::string Describe(const Sample& s,uint64_t now) {
    if(!s.tick || now<s.tick || now-s.tick>2000)return {};
    const char* sep=" \xc2\xb7 ";
    std::string text;
    switch(s.path) {
    case Path::Off:text=std::string("FilmFI off")+sep+"Smooth Motion off"+sep+"Original frames";break;
    case Path::Bypass:
        text=s.strength ? "Original frames" : std::string("FilmFI off")+sep+"Original frames";
        break;
    case Path::Smooth:text=std::string("FilmFI off")+sep+"Smooth Motion active";break;
    case Path::SmoothFallback:text="Smooth Motion fallback";break;
    case Path::FilmGenerated:text="FilmFI active";break;
    case Path::ProviderUnavailable:text="FilmFI unavailable (original frames)";break;
    case Path::FilmOriginal:text="FilmFI (original frames only)";break;
    default:return {};
    }
    text+=sep+Rate(s.inputHz)+" fps \xe2\x86\x92 "+Rate(s.displayHz)+" Hz";
    if(s.strength) {
        if(s.path==Path::SmoothFallback || s.path==Path::Bypass)text+=std::string(sep)+"FilmFI bypassed";
        else text+=std::string(sep)+Name(s.effect)+sep+std::to_string(s.strength)+"% strength";
    }
    return text;
}
class Tracker {
    Sample latest{};
    uint64_t lastGenerated=0,lastUnavailable=0,epoch=0;
    bool film=false;
    MotionConfig::AdvancedOverrides advanced{};
public:
    bool Submit(uint64_t now,uint64_t generation,const MotionConfig::Settings& m,
        double source,double display,bool eligible,bool mixing,bool generated,bool unavailable,Sample& out) {
        const auto effect=eligible?SelectedEffect(m):Effect::Film;
        const auto strength=m.filmFi?unsigned(m.filmFiStrength):0u;
        if(!latest.tick || now-latest.tick>2000 || epoch!=generation || eligible!=film ||
           effect!=latest.effect || strength!=latest.strength || advanced!=m.advanced ||
           std::fabs(source-latest.inputHz)>.02 || std::fabs(display-latest.displayHz)>.04)
            lastGenerated=lastUnavailable=0;
        advanced=m.advanced;
        film=eligible;
        epoch=generation;
        if(eligible && unavailable)lastUnavailable=now;
        if(eligible && generated){lastGenerated=now;lastUnavailable=0;}
        const auto path=eligible ?
            (lastGenerated && now-lastGenerated<=1000 ? Path::FilmGenerated :
                lastUnavailable && now-lastUnavailable<=1000?Path::ProviderUnavailable:Path::FilmOriginal) :
            mixing ? (m.filmFi?Path::SmoothFallback:Path::Smooth) :
                (m.filmFi || m.smoothMotion!="off"?Path::Bypass:Path::Off);
        if(latest.tick && now-latest.tick<200 && latest.path==path && latest.effect==effect &&
           latest.strength==strength)return false;
        latest={now,path,effect,strength,source,display};
        out=latest;
        return true;
    }
};

struct Shared {volatile LONG serial;Sample sample;};
inline std::wstring Mapping(DWORD pid) {
    return L"Local\\VideoProcessor.MotionPlayback.v1."+std::to_wstring(pid);
}
class Writer {
    HANDLE mapping=nullptr;
    Shared* shared=nullptr;
    Tracker tracker;
public:
    Writer() {
        mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(Shared),Mapping(GetCurrentProcessId()).c_str());
        if(mapping)shared=static_cast<Shared*>(MapViewOfFile(mapping,FILE_MAP_WRITE,0,0,sizeof(Shared)));
    }
    Writer(const Writer&)=delete;
    Writer& operator=(const Writer&)=delete;
    ~Writer() {if(shared)UnmapViewOfFile(shared);if(mapping)CloseHandle(mapping);}
    void Submit(uint64_t generation,const MotionConfig::Settings& settings,double source,double display,
        bool film,bool mixing,bool generated,bool unavailable) {
        Sample next;
        if(!shared || !tracker.Submit(GetTickCount64(),generation,settings,source,display,
            film,mixing,generated,unavailable,next))return;
        const LONG before=shared->serial;
        if((before&1) || InterlockedCompareExchange(&shared->serial,before+1,before)!=before)return;
        shared->sample=next;
        InterlockedIncrement(&shared->serial);
    }
};
inline std::string Read(DWORD pid) {
    if(!pid)return {};
    HANDLE mapping=OpenFileMappingW(FILE_MAP_READ,FALSE,Mapping(pid).c_str());
    if(!mapping)return {};
    const auto* shared=static_cast<const Shared*>(MapViewOfFile(mapping,FILE_MAP_READ,0,0,sizeof(Shared)));
    Sample sample;
    if(shared) {
        const LONG before=shared->serial;
        MemoryBarrier();
        sample=shared->sample;
        MemoryBarrier();
        if((before&1) || shared->serial!=before)sample.tick=0;
        UnmapViewOfFile(shared);
    }
    CloseHandle(mapping);
    return Describe(sample,GetTickCount64());
}
}
