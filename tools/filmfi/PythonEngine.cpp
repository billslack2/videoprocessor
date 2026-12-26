// Local alternative to FilmFI's trt_engine.cpp for the methods used by
// Provider.cpp. Tensor addresses and the asynchronous CUDA stream are passed
// directly to NVIDIA's matching TensorRT-RTX Python binding. No Python code,
// engine compilation, GIL acquisition or GPU synchronization on VP's draw path.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <Python.h>
#include <mutex>
#include "trt_engine.h"
#include "cuda_util.h"

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace filmfi {
namespace {
struct Release { void operator()(PyObject* p) const { Py_DECREF(p); } };
using Object = std::unique_ptr<PyObject, Release>;

[[noreturn]] void Fail(const char* operation) {
    Object error(PyErr_GetRaisedException());
    Object description(error ? PyObject_Str(error.get()) : nullptr);
    const auto* text = description ? PyUnicode_AsUTF8(description.get()) : nullptr;
    PyErr_Clear();
    throw CoreError(std::string("FilmFI ") + operation + (text ? ": " : "") + (text ? text : ""));
}

Object Checked(PyObject* obj, const char* operation) {
    if (!obj) Fail(operation);
    return Object(obj);
}

void Initialize() {
    if (Py_IsInitialized()) throw CoreError("FilmFI requires its own isolated Python runtime");
    std::wstring path(32768, L'\0');
    const auto len = GetModuleFileNameW(reinterpret_cast<HMODULE>(&__ImageBase),
                                        path.data(), static_cast<DWORD>(path.size()));
    if (!len || len >= path.size()) throw CoreError("Cannot find FilmFI module directory");
    path.resize(len);
    const auto home = std::filesystem::path(path).parent_path() / L"python";
    struct Config {
        PyConfig cfg;
        Config() { PyConfig_InitIsolatedConfig(&cfg); }
        ~Config() { PyConfig_Clear(&cfg); }
    } setup;
    auto& config = setup.cfg;
    config.install_signal_handlers = 0;
    config.site_import = 0;
    config.write_bytecode = 0;
    config.module_search_paths_set = 1;
    auto check = [](PyStatus status) {
        if (PyStatus_Exception(status))
            throw CoreError(status.err_msg ? status.err_msg : "FilmFI Python startup failed");
    };
    check(PyConfig_SetString(&config, &config.home, home.c_str()));
    check(PyWideStringList_Append(&config.module_search_paths, (home / L"python313.zip").c_str()));
    check(PyWideStringList_Append(&config.module_search_paths, home.c_str()));
    check(Py_InitializeFromConfig(&config));
    // CPython and its native extension modules must outlive every GPU worker,
    // including profile changes. Never finalize CPython from a DLL destructor.
    PyEval_SaveThread();
}

struct Gil {
    PyGILState_STATE state = PyGILState_Ensure();
    ~Gil() { PyGILState_Release(state); }
};

// Protected by the GIL. Leave upstream trt_engine.h and its ABI untouched.
struct Instance {
    Object owner, context;
};
std::map<const TrtEngine*, Instance> engines;
std::once_flag once;
}

TrtEngine::TrtEngine() = default;

TrtEngine::~TrtEngine() {
    if (!Py_IsInitialized()) return;
    Gil lock;
    auto it = engines.find(this);
    if (it != engines.end()) {
        it->second.context.reset();
        Object closed(PyObject_CallMethod(it->second.owner.get(), "close", nullptr));
        if (!closed) PyErr_Clear();
        engines.erase(it);
    }
}

void TrtEngine::LoadOrBuild(const std::string& model, const std::string& cache,
                            const BuildOptions& opt, const LogFn&) {
    std::call_once(once, Initialize);
    Gil lock;
    auto module = Checked(PyImport_ImportModule("vp_filmfi_engine"), "binding import");
    auto owner = Checked(PyObject_CallMethod(module.get(), "Engine", "ssiiKi", model.c_str(),
        cache.c_str(), opt.net_w, opt.net_h, static_cast<unsigned long long>(opt.workspace_bytes),
        opt.optimization_level), "engine initialization");
    auto context = Checked(PyObject_GetAttrString(owner.get(), "context"), "context");
    if (!engines.emplace(this, Instance{std::move(owner), std::move(context)}).second)
        throw CoreError("FilmFI engine already initialized");
}

std::vector<long long> TrtEngine::Shape(const char* name) const {
    Gil lock;
    auto shape = Checked(PyObject_CallMethod(engines.at(this).owner.get(), "shape", "s", name), "shape");
    if (!PyTuple_Check(shape.get())) throw CoreError("FilmFI invalid tensor dimensions");
    std::vector<long long> result;
    for (Py_ssize_t i = 0; i < PyTuple_Size(shape.get()); ++i) {
        result.push_back(PyLong_AsLongLong(PyTuple_GetItem(shape.get(), i)));
        if (PyErr_Occurred()) Fail("dimension");
    }
    return result;
}

size_t TrtEngine::Elements(const char* name) const {
    size_t count = 1;
    for (const auto dimension : Shape(name)) {
        if (dimension <= 0 || count > SIZE_MAX / static_cast<size_t>(dimension))
            throw CoreError("FilmFI invalid tensor element count");
        count *= static_cast<size_t>(dimension);
    }
    return count;
}

std::string TrtEngine::Tag(int device) {
    cudaDeviceProp props{};
    FILMFI_CUDA(cudaGetDeviceProperties(&props, device));
    // Prepare-PythonEngine.ps1 pins the matching DLLs and bindings.
    return "trt1.8.2_sm" + std::to_string(props.major) + std::to_string(props.minor);
}

size_t TrtEngine::Bytes(const char* name) const {
    Gil lock;
    auto size = Checked(PyObject_CallMethod(engines.at(this).owner.get(), "size", "s", name), "size");
    auto bytes = PyLong_AsSize_t(size.get());
    if (PyErr_Occurred()) Fail("size");
    return bytes;
}

void TrtEngine::SetTensor(const char* name, void* device) {
    Gil lock;
    auto ok = Checked(PyObject_CallMethod(engines.at(this).context.get(), "set_tensor_address",
        "sK", name, reinterpret_cast<unsigned long long>(device)), "set_tensor_address");
    if (ok.get() != Py_True) throw CoreError(std::string("FilmFI cannot bind ") + name);
}

void TrtEngine::Enqueue(cudaStream_t stream) {
    Gil lock;
    auto ok = Checked(PyObject_CallMethod(engines.at(this).context.get(), "execute_async_v3",
        "K", reinterpret_cast<unsigned long long>(stream)), "execute_async_v3");
    if (ok.get() != Py_True) throw CoreError("FilmFI enqueue failed");
}
} // namespace filmfi
