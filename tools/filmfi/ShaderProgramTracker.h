#pragma once
#include <vprenderer/VpShaderCache.h>
#include <libplacebo/log.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <set>

namespace ShaderProgramTracker {
static_assert(PL_API_VER==388, "Review the D3D11 cache format before changing libplacebo");

// Recognize program reinsertions separately from e.g. regenerated LUTs.
// gpu_pass.c packs seven binding counts, three lengths and one flag before
// the binding arrays and the vertex/pixel or compute DXBC payloads.
inline int programStages(pl_cache_obj obj) {
    uint32_t header[10];
    size_t offset=sizeof(header)+1;
    if (!obj.data || obj.size<offset) return 0;
    std::memcpy(header,obj.data,sizeof(header));
    for (int i=0;i<7;++i) offset+=size_t(header[i])*4;
    const bool compute=header[9]!=0;
    if (compute ? header[7] || header[8] : !header[7] || !header[8]) return 0;
    for (int i=7;i<10;++i) if (header[i]) {
        if (header[i]<4 || offset+header[i]>obj.size ||
            std::memcmp(static_cast<const char*>(obj.data)+offset,"DXBC",4)) return 0;
        offset+=header[i];
    }
    return offset==obj.size ? (compute ? 1 : 2) : 0;
}

// The private preparation devices log to nullptr. API 388 calls get only for
// misses, then set after successful pass creation on BOTH a hit and a miss.
// Observe that same shared cache across all synthetic devices. In verification,
// additionally require that every pass was present in the original seed.
struct Tracker {
    const VpShaderCache::StartupObjects* lookup=nullptr;
    std::mutex lock;
    std::set<uint64_t> original,missing,used;
    int hits=0,misses=0,stages=0,translated=0,errors=0;
    bool failed=false;
    void reset() {
        missing.clear(); used.clear();
        hits=misses=stages=translated=errors=0;
    }
    static void log(void* data,pl_log_level level,const char* message) {
        auto& t=*static_cast<Tracker*>(data);
        std::lock_guard<std::mutex> guard(t.lock);
        if (level<=PL_LOG_ERR) { ++t.errors; std::fprintf(stderr,"%s\n",message); }
        if (!std::strncmp(message,"Spent ",6) && std::strstr(message,"translating GLSL to SPIR-V"))
            ++t.translated;
    }
    static void seed(void* data,pl_cache_obj obj) {
        auto& t=*static_cast<Tracker*>(data);
        try { if (programStages(obj)) t.original.insert(obj.key); }
        catch (...) { t.failed=true; }
    }
    static pl_cache_obj get(void* data,uint64_t key) {
        auto& t=*static_cast<Tracker*>(data);
        std::lock_guard<std::mutex> guard(t.lock);
        if (t.lookup) {
            const auto program=t.lookup->Lookup(key);
            if (program.size) return program;
        }
        try { t.missing.insert(key); }
        catch (...) { t.failed=true; }
        return {};
    }
    static void set(void* data,pl_cache_obj obj) {
        auto& t=*static_cast<Tracker*>(data);
        std::lock_guard<std::mutex> guard(t.lock);
        try {
            const bool missed=t.missing.erase(obj.key)!=0;
            const int stages=programStages(obj);
            if (!stages) return;
            t.used.insert(obj.key);
            if (missed) { ++t.misses; t.stages+=stages; }
            else ++t.hits;
        } catch (...) { t.failed=true; }
    }
};
}
