#pragma once
#include <cstdint>

struct ID3D11Device;
struct ID3D11Texture2D;

namespace VpFilmFi {
// Private, versioned x64 ABI. All calls run on a single worker. Textures
// belong to the provider until destroy, with two alternating GPU mailboxes.
constexpr unsigned Slots=2, MaxOutputs=3;
struct Surfaces {
    ID3D11Texture2D* input[2]{};
    ID3D11Texture2D* output[MaxOutputs]{};
};
enum class Effect : unsigned { Standard, Subframe, Pan, Adaptive, NativeFive, NativeAdaptive, NativeFiveAdaptive };
inline bool NativeExposure(Effect e) {
    return e==Effect::NativeFive || e==Effect::NativeAdaptive || e==Effect::NativeFiveAdaptive;
}
// Native exposure jobs publish one pair average at t=.5. In the five-sample
// modes the two RGB samples at t=.25 and t=.75 are combined before upload.
// Only native adaptive results use the internal surface alpha as confidence.
struct Report {
    unsigned analysisWidth=0;
    bool retry=false;
    float correctionPixels=0;
};
struct Job {
    uint64_t a=0,b=0; // unique processed signatures, never source indexes
    unsigned slot=0,count=0;
    double phase[MaxOutputs]{};
    int strength=60;
    Effect effect=Effect::Standard;
};
enum class Result : int { Error=-1, Original=0, Generated=1 };
struct Api {
    void* (*create)(ID3D11Device*,unsigned,unsigned,const wchar_t*,Surfaces*,char*,unsigned);
    Result (*process)(void*,const Job*,Report*,char*,unsigned);
    void (*destroy)(void*);
};
using LoadApi=const Api* (*)();

// Optional VpFilmFiV4 export. Existing V2/V3 jobs and the surface layout
// stay unchanged. For one full-strength midpoint, processAt writes only
// output[outputIndex] in job.slot. The other outputs may still be sampled.
struct ApiV4 {
    Api base;
    Result (*processAt)(void*,const Job*,unsigned outputIndex,Report*,char*,unsigned);
};
using LoadApiV4=const ApiV4* (*)();

// V5 passes a worker policy separately, so older callers still provide exactly
// the V2 Job and Report layouts. Processing{} reproduces the V4 policy,
// including the two-size network for Effect::Adaptive.
struct Processing {
    unsigned analysisWidth=720; // 480, 720 or 960 at UHD, zero for adaptive film
    unsigned retry=1;           // re-analyze a fast pair immediately
    unsigned panLimit=15;       // basis points of picture width
    unsigned spacing=8;         // denominator of the subframe anchor interval
    unsigned sensitivity=100;   // camera speed multiplier, percent
    bool operator==(const Processing& other) const {
        return analysisWidth==other.analysisWidth && retry==other.retry &&
               panLimit==other.panLimit && spacing==other.spacing && sensitivity==other.sensitivity;
    }
    bool operator!=(const Processing& other) const {return !(*this==other);}
    bool valid() const {
        return (analysisWidth==0 || analysisWidth==480 || analysisWidth==720 || analysisWidth==960) &&
               retry<=1 && (panLimit==5 || panLimit==10 || panLimit==15) &&
               (spacing==8 || spacing==16) && (sensitivity==50 || sensitivity==100 || sensitivity==200);
    }
};
struct ApiV5 {
    ApiV4 v4;
    Result (*processAdvanced)(void*,const Job*,unsigned outputIndex,const Processing*,Report*,char*,unsigned);
};
using LoadApiV5=const ApiV5* (*)();
}
