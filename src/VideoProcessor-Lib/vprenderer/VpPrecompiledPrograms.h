#pragma once

#include <vprenderer/VpShaderCache.h>
#include <vprenderer/VpProgramBundleId.h>
#include <windows.h>
#include <string>
#include <fstream>

namespace VpProgramBundle {
static_assert(PL_API_VER == 388, "Review program compatibility when changing the renderer ABI");

// Resolve the actual loaded modules, not a working-directory copy. Only the
// renderer and its shader translators are pinned here. libplacebo additionally
// keys every request by shader sources, compiler versions and D3D feature level.
using Hash = std::string (*)(const void*, size_t);
inline bool Read(const wchar_t* path, size_t size, const char* digest,
                 Hash hash, std::vector<uint8_t>& data)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file || file.tellg() != std::streamoff(size)) return false;
    data.resize(size);
    return file.seekg(0) && file.read(reinterpret_cast<char*>(data.data()), size) &&
        hash(data.data(), size) == digest;
}

// Only during initialization, before any GPU or worker attaches to the cache.
// Fail closed on partial/corrupt files and leave the local cache untouched.
inline const char* Install(pl_cache cache, VpShaderCache::StartupObjects& startup,
                           Hash hash) noexcept
{
    try {
        std::wstring directory;
        std::vector<uint8_t> data;
        for (const auto& runtime : Required) {
            const HMODULE module = GetModuleHandleW(runtime.name);
            if (!module) return "runtime-unavailable";
            wchar_t path[32768];
            const auto length = GetModuleFileNameW(module, path, ARRAYSIZE(path));
            if (!length || length >= ARRAYSIZE(path) ||
                !Read(path, runtime.bytes, runtime.digest, hash, data)) return "runtime-mismatch";
            if (directory.empty()) {
                directory.assign(path, length);
                const auto sep = directory.find_last_of(L"\\/");
                if (sep == std::wstring::npos) return "runtime-path";
                directory.resize(sep + 1);
            }
        }
        directory += L"precompiled\\";
        directory.append(Version, Version + sizeof(Version) - 1);
        directory += L"\\Programs.bin";
        if (!Read(directory.c_str(), Bytes, Digest, hash, data))
            return "missing-or-invalid";
        struct Temporary {
            pl_cache value = pl_cache_create(nullptr);
            ~Temporary() { pl_cache_destroy(&value); }
        } bundle;
        if (!bundle.value || pl_cache_load(bundle.value, data.data(), data.size()) != Count ||
            pl_cache_objects(bundle.value) != Count) return "invalid-programs";
        if (!startup.InstallPrograms(cache, bundle.value)) return "snapshot-unavailable";
        return "ready";
    } catch (...) {
        return "unavailable";
    }
}
}
