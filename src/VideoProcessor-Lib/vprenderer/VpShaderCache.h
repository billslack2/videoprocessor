#pragma once

#include <libplacebo/cache.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>
#include <istream>
#include <ostream>

namespace VpShaderCache {
// API 388 allocates on insertion. These are eviction thresholds, with
// additional disk space for the serialized entry headers and padding.
constexpr size_t MiB = size_t{1} << 20;
constexpr size_t MaxPayload = 4096 * MiB;
constexpr size_t MaxObject = 512 * MiB;
constexpr size_t MaxFile = 5120 * MiB;

inline void Configure(pl_cache_params& params)
{
    params.max_total_size = MaxPayload;
    params.max_object_size = MaxObject;
}

// API 388 transfers ownership on pl_cache_get. Until the caller puts an
// object back, a second device sees a miss even for a fully populated cache.
// Copy at initialization, outside worker lifetimes. Concurrent readers never
// touch the primary cache or wait for another device to finish compilation.
class StartupObjects {
    struct Copy {
        std::vector<unsigned char> bytes;
        bool bundled;
    };
    std::unordered_map<uint64_t,Copy> copies;
    mutable std::atomic<unsigned> reuses{0}, programHits{0};
    bool full=false;
public:
    // Only after destruction or reset of the attached cache and its users.
    void Clear() {
        copies.clear();
        full=false;
        reuses.store(0,std::memory_order_relaxed);
        programHits.store(0,std::memory_order_relaxed);
    }
    // Install the shipped programs first, before Include copies local objects.
    // The primary cache wins before its get callback, so remove only matching
    // keys. A first request (or concurrent checkout) now sees the shipped bytes.
    // Other keys, including LUTs and machine-specific variants, remain local.
    bool InstallPrograms(pl_cache primary, pl_cache programs) {
        if (!primary || !programs || !copies.empty()) return false;
        Include(programs);
        if (full || copies.empty() || copies.size()!=size_t(pl_cache_objects(programs))) {
            Clear();
            return false;
        }
        for (auto& entry : copies) {
            entry.second.bundled=true;
            pl_cache_obj erase{};
            erase.key=entry.first;
            pl_cache_set(primary,&erase); // API 388: zero size deletes the key.
        }
        return true;
    }
    unsigned ProgramHits() const { return programHits.load(std::memory_order_relaxed); }
    void Include(pl_cache cache) {
        pl_cache_iterate(cache,[](void* context,pl_cache_obj obj) {
            auto& self=*static_cast<StartupObjects*>(context);
            if (self.full || !obj.size || self.copies.count(obj.key)) return;
            const auto* bytes=static_cast<const unsigned char*>(obj.data);
            try {
                self.copies.emplace(obj.key,Copy{{bytes,bytes+obj.size},false});
            } catch (...) {
                // Backing store is optional. Never throw through the C ABI.
                self.full=true;
            }
        },this);
    }
    size_t Size() const { return copies.size(); }
    unsigned Reuses() const { return reuses.load(std::memory_order_relaxed); }
    pl_cache_obj Lookup(uint64_t key) const {
        const auto it=copies.find(key);
        if (it==copies.end()) return {};
        const auto& data=it->second.bytes;
        if (it->second.bundled) programHits.fetch_add(1,std::memory_order_relaxed);
        // API 388 allows externally owned storage with null free. D3D11
        // reads the bytes, and LUT resize allocates its own storage for
        // externally owned objects. The vectors outlive the attached cache.
        // No allocation or large copy on the render thread.
        reuses.fetch_add(1,std::memory_order_relaxed);
        return {key,const_cast<unsigned char*>(data.data()),data.size(),nullptr};
    }
};

// Initialization and shutdown only. libplacebo owns the cache lock across
// each traversal. Stream one object at a time to avoid a second full copy.
inline int Load(pl_cache cache, std::istream& input, size_t length)
{
    if (!length || length > MaxFile) return -1;
    // The pinned API 388 v1 reader first requests a 16-byte file header,
    // then 24-byte entry headers and four-byte-aligned payloads. Validate
    // the declared size before libplacebo allocates each payload. It can
    // otherwise also report a positive partial count on a bad last checksum.
    struct Reader {
        std::istream& input;
        size_t left, payload=0, total=0;
        uint32_t expected=0;
        bool header=true;
    } reader{input, length};
    const int count = pl_cache_load_ex(cache, [](void* priv, size_t size, void* data) {
        auto& r = *static_cast<Reader*>(priv);
        if (size > r.left || !r.input.read(static_cast<char*>(data), size)) return false;
        r.left -= size;
        if (r.header) {
            if (size!=16) return false;
            r.header=false;
            std::memcpy(&r.expected,static_cast<char*>(data)+12,4);
            return r.expected<=r.left/28;
        }
        if (r.payload) {
            if (r.payload!=size) return false;
            r.payload=0;
            return true;
        }
        if (size!=24) return false;
        uint64_t bytes;
        std::memcpy(&bytes,static_cast<char*>(data)+8,8);
        if (!bytes || bytes>MaxObject || bytes>MaxPayload-r.total) return false;
        r.total+=bytes;
        r.payload=(bytes+3)&~size_t(3);
        return r.payload<=r.left;
    }, &reader);
    return reader.left || reader.payload || !input || count<0 ||
        static_cast<uint32_t>(count)!=reader.expected ? -1 : count;
}

inline size_t Save(pl_cache cache, std::ostream& output)
{
    struct Writer { std::ostream& output; size_t bytes; } writer{output, 0};
    const int count = pl_cache_save_ex(cache, [](void* priv, size_t size, const void* data) {
        auto& w = *static_cast<Writer*>(priv);
        if (size > MaxFile - w.bytes) {
            w.output.setstate(std::ios::failbit);
            return;
        }
        if (w.output && w.output.write(static_cast<const char*>(data), size))
            w.bytes += size;
    }, &writer);
    return count > 0 && output ? writer.bytes : 0;
}
}
