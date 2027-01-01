#include "deepcw_session.hpp"

#include "ort/onnxruntime_c_api.h"

#include <cstdint>
#include <iostream>
#include <mutex>
#include <streambuf>

#ifdef _WIN32
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <vector>
#else
#include <dlfcn.h>
#include <unistd.h>
#include <climits>
#include <vector>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

namespace Cw {
namespace DeepCw {

namespace {

// Some distro ONNX Runtime builds double-register the ONNX operator schemas
// and dump hundreds of "Schema error: ... already registered" lines to
// std::cerr on the first CreateSession(). Redirect cerr to a null buffer for
// that one call; real failures are still returned through OrtStatus.
class NullStreambuf : public std::streambuf {
protected:
    int overflow(int c) override { return c; }
};

std::mutex& cerr_mutex() {
    static std::mutex mutex;
    return mutex;
}

#ifdef _WIN32
std::wstring widen(std::string const& utf8) {
    int const length = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
    if (length <= 1) return std::wstring();
    std::wstring wide(static_cast<size_t>(length), L' ');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, &wide[0], length);
    wide.resize(static_cast<size_t>(length - 1));
    return wide;
}

std::string narrow(std::wstring const& wide) {
    int const length = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (length <= 1) return std::string();
    std::string utf8(static_cast<size_t>(length), ' ');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, &utf8[0], length, nullptr, nullptr);
    utf8.resize(static_cast<size_t>(length - 1));
    return utf8;
}

char const* const kRedistHint = "Install the current Microsoft Visual C++ "
    "Redistributable x64 (https://aka.ms/vs/17/release/vc_redist.x64.exe)";

// The file version of a DLL: 14 and 44 for 14.44.35211.0.
bool file_version(std::wstring const& path, unsigned& major, unsigned& minor) {
    DWORD handle = 0;
    DWORD const size = GetFileVersionInfoSizeW(path.c_str(), &handle);
    if (size == 0) return false;
    std::vector<char> data(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return false;
    VS_FIXEDFILEINFO* info = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &length)
        || !info || length < sizeof(VS_FIXEDFILEINFO)) return false;
    major = HIWORD(info->dwFileVersionMS);
    minor = LOWORD(info->dwFileVersionMS);
    return true;
}

// The linker version in the PE header of a DLL: the Visual C++ toolset it
// was built with (14.44). It needs a runtime of that version or newer.
bool linker_version(std::wstring const& path, unsigned& major, unsigned& minor) {
    HANDLE const file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    unsigned char head[4096];
    DWORD got = 0;
    BOOL const ok = ReadFile(file, head, sizeof head, &got, nullptr);
    CloseHandle(file);
    if (!ok || got < 0x40) return false;
    DWORD const pe = head[0x3c] | head[0x3d] << 8 | head[0x3e] << 16
        | static_cast<DWORD>(head[0x3f]) << 24;
    if (pe > got - 28 || head[pe] != 'P' || head[pe + 1] != 'E' || head[pe + 2] || head[pe + 3])
        return false;
    major = head[pe + 24 + 2];   // IMAGE_OPTIONAL_HEADER: MajorLinkerVersion
    minor = head[pe + 24 + 3];   // MinorLinkerVersion
    return true;
}

// The msvcp140.dll onnxruntime.dll will get: one already in the process,
// else the one in its own folder, else the one in System32. Empty: none.
std::wstring runtime_path(std::wstring const& folder) {
    wchar_t buffer[MAX_PATH];
    if (HMODULE const loaded = GetModuleHandleW(L"msvcp140.dll")) {
        DWORD const length = GetModuleFileNameW(loaded, buffer, MAX_PATH);
        if (length > 0 && length < MAX_PATH) return std::wstring(buffer, length);
    }
    std::wstring const local = folder + L"msvcp140.dll";
    if (GetFileAttributesW(local.c_str()) != INVALID_FILE_ATTRIBUTES) return local;
    UINT const length = GetSystemDirectoryW(buffer, MAX_PATH);
    if (length > 0 && length < MAX_PATH) {
        std::wstring const system = std::wstring(buffer, length) + L"\\msvcp140.dll";
        if (GetFileAttributesW(system.c_str()) != INVALID_FILE_ATTRIBUTES) return system;
    }
    return std::wstring();
}

// Path, size and time of a file, one line: what the crash guard compares.
std::string file_key(std::wstring const& path) {
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (path.empty() || !GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data))
        return narrow(path) + " -\n";
    uint64_t const size = static_cast<uint64_t>(data.nFileSizeHigh) << 32 | data.nFileSizeLow;
    uint64_t const time = static_cast<uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32
        | data.ftLastWriteTime.dwLowDateTime;
    return narrow(path) + ' ' + std::to_string(size) + ' ' + std::to_string(time) + '\n';
}

// ONNX Runtime that ends the program (an access violation in its own code,
// not an error it returns) ended it at every start again: the program starts
// in the mode it was left in, CW (DJ7YP, 2026-11-24). So a file in the temp
// folder says "inside ONNX Runtime" from before onnxruntime.dll is loaded
// until the first decode, or the normal end of the program. Left behind by a
// process that is gone, with the same onnxruntime.dll and msvcp140.dll,
// DeepCW is not loaded and CW decodes with GT.
class CrashGuard {
public:
    ~CrashGuard() { end(); }

    // false: the last start ended inside ONNX Runtime, the reason in error
    bool begin(std::string const& key, std::string& error) {
        std::lock_guard<std::mutex> lock(mutex_);
        wchar_t temp[MAX_PATH + 1];
        DWORD const length = GetTempPathW(MAX_PATH + 1, temp);
        if (length == 0 || length > MAX_PATH) return true;
        path_ = std::wstring(temp, length) + L"ws-deepcw-guard.txt";

        std::string last;
        if (FILE* const file = _wfopen(path_.c_str(), L"rb")) {
            char buffer[1024];
            size_t got;
            while ((got = fread(buffer, 1, sizeof buffer, file)) > 0) last.append(buffer, got);
            fclose(file);
        }
        // "pid <n>\n" + key: another instance still loading is no crash
        size_t const eol = last.find('\n');
        if (last.compare(0, 4, "pid ") == 0 && eol != std::string::npos
            && last.compare(eol + 1, std::string::npos, key) == 0) {
            DWORD const pid = static_cast<DWORD>(std::strtoul(last.c_str() + 4, nullptr, 10));
            HANDLE const process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            DWORD code = 0;
            bool const alive = process && GetExitCodeProcess(process, &code) && code == STILL_ACTIVE;
            if (process) CloseHandle(process);
            if (!alive) {
                error = std::string("DeepCW ended this program the last time CW started "
                    "(in onnxruntime.dll), so CW decodes with GT. ") + kRedistHint
                    + ". DeepCW is tried again when onnxruntime.dll or msvcp140.dll "
                    "change, or once " + narrow(path_) + " is deleted";
                path_.clear();
                return false;
            }
        }
        if (FILE* const file = _wfopen(path_.c_str(), L"wb")) {
            std::string const text = "pid " + std::to_string(GetCurrentProcessId()) + '\n' + key;
            fwrite(text.data(), 1, text.size(), file);
            fclose(file);
            armed_ = true;
        }
        return true;
    }

    void end() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!armed_) return;
        armed_ = false;
        DeleteFileW(path_.c_str());
    }

private:
    std::mutex mutex_;
    std::wstring path_;
    bool armed_ = false;
};

CrashGuard& crash_guard() {
    static CrashGuard guard;
    return guard;
}
#endif

// The ONNX Runtime entry point.
//
// On Windows the runtime is not linked: onnxruntime.dll is loaded here, by
// its full path, from the folder of the program. Windows has an
// onnxruntime.dll of its own in System32 (1.17 on Windows 11), and the loader
// took that one whenever no other copy lay next to the program. It is too old
// for this API version, GetApi() returned null and the decoder printed
// nothing, without a word. Loaded by path it is our copy or none, the program
// starts without the DLL too, and the build needs no ONNX Runtime library.
OrtApiBase const* ort_api_base(std::string& error) {
#ifdef _WIN32
    static std::once_flag once;
    static OrtApiBase const* base = nullptr;
    static std::string failure;

    std::call_once(once, []() {
        wchar_t program[MAX_PATH];
        DWORD const length = GetModuleFileNameW(nullptr, program, MAX_PATH);
        if (length == 0 || length >= MAX_PATH) {
            failure = "cannot find the folder of the program";
            return;
        }
        std::wstring path(program, length);
        path.erase(path.find_last_of(L"\\/") + 1);
        std::wstring const folder = path;
        path += L"onnxruntime.dll";

        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
            failure = narrow(path) + " is missing. DeepCW needs the "
                "onnxruntime.dll of ONNX Runtime 1.23 or newer in the folder "
                "of the program (the one that comes with Windows is too old)";
            return;
        }

        // onnxruntime.dll needs the Visual C++ runtime of the toolset it was
        // built with, or newer. With an older msvcp140.dll it does not return
        // an error, it ends the program at its first lock (DJ7YP, 2026-11-24:
        // a new notebook, its System32 copy as it came from the maker).
        std::wstring const runtime = runtime_path(folder);
        unsigned need_major = 0, need_minor = 0, have_major = 0, have_minor = 0;
        if (!runtime.empty() && linker_version(path, need_major, need_minor) && need_major == 14
            && file_version(runtime, have_major, have_minor)
            && (have_major < need_major || (have_major == need_major && have_minor < need_minor))) {
            failure = narrow(runtime) + " is version " + std::to_string(have_major) + '.'
                + std::to_string(have_minor) + ", onnxruntime.dll needs "
                + std::to_string(need_major) + '.' + std::to_string(need_minor)
                + " or newer. " + kRedistHint;
            return;
        }
        if (!crash_guard().begin(file_key(path) + file_key(runtime), failure)) return;

        // LOAD_WITH_ALTERED_SEARCH_PATH: its own DLLs from its own folder
        HMODULE const module = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!module) {
            DWORD const code = GetLastError();
            failure = "cannot load " + narrow(path) + " (Windows error "
                + std::to_string(code) + ")";
            if (code == ERROR_MOD_NOT_FOUND) failure += ". " + std::string(kRedistHint);
            return;
        }
        typedef OrtApiBase const* (ORT_API_CALL* EntryPoint)(void);
        EntryPoint const entry = reinterpret_cast<EntryPoint>(
            reinterpret_cast<void*>(GetProcAddress(module, "OrtGetApiBase")));
        if (!entry) {
            failure = narrow(path) + " is not an ONNX Runtime";
            return;
        }
        base = entry();
        if (!base) failure = narrow(path) + " gave no API";
    });

    if (!base) error = failure;
    return base;
#else
    // Linux and macOS: not linked either (N6NU, 2026-11-12). A linked ws did
    // not start at all without libonnxruntime ("error while loading shared
    // libraries: libonnxruntime.so.1", OH2GQC); loaded here, ws starts and
    // only CW says what is missing. The build needs no ONNX Runtime.
    static std::once_flag once;
    static OrtApiBase const* base = nullptr;
    static std::string failure;

    std::call_once(once, []() {
        std::string dir;   // the folder of the program, with a trailing '/'
#ifdef __APPLE__
        char program[PATH_MAX];
        uint32_t size = sizeof program;
        if (_NSGetExecutablePath(program, &size) == 0) dir = program;
        char const* const name = "libonnxruntime.dylib";
#else
        char program[PATH_MAX];
        ssize_t const length = readlink("/proc/self/exe", program, sizeof program - 1);
        if (length > 0) dir.assign(program, static_cast<size_t>(length));
        char const* const name = "libonnxruntime.so.1";
#endif
        if (!dir.empty()) dir.erase(dir.find_last_of('/') + 1);

        std::vector<std::string> tries;
        if (!dir.empty()) {
#ifdef __APPLE__
            tries.push_back(dir + "../Frameworks/" + name);   // inside ws.app
#else
            tries.push_back(dir + "../lib/ws/" + name);       // the package's own copy
            tries.push_back(dir + "../lib/" + name);
#endif
            tries.push_back(dir + name);
        }
        tries.push_back(name);   // the system search: LD_LIBRARY_PATH, ld.so.cache, ...
#ifdef __APPLE__
        tries.push_back(std::string("/opt/homebrew/lib/") + name);   // Homebrew, Apple Silicon
        tries.push_back(std::string("/usr/local/lib/") + name);      // Homebrew, Intel
#else
        tries.push_back("libonnxruntime.so");
        tries.push_back(std::string("/usr/local/lib/") + name);      // copied there, ldconfig not run
        tries.push_back("/usr/local/lib/libonnxruntime.so");
#endif

        void* module = nullptr;
        std::string last;
        for (std::string const& path : tries) {
            module = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
            if (module) break;
            char const* const why = dlerror();
            if (why && path == name) last = why;   // the system search's reason
        }
        if (!module) {
            failure = std::string(name) + " not found. DeepCW needs ONNX Runtime "
                "1.23 or newer: "
#ifdef __APPLE__
                "brew install onnxruntime"
#else
                "copy libonnxruntime.so* from the lib folder of "
                "onnxruntime-linux-<x64|aarch64>-<version>.tgz "
                "(https://github.com/microsoft/onnxruntime/releases) to "
                "/usr/local/lib and run sudo ldconfig"
#endif
                ;
            if (!last.empty()) failure += " (" + last + ")";
            return;
        }
        typedef OrtApiBase const* (ORT_API_CALL* EntryPoint)(void);
        EntryPoint const entry = reinterpret_cast<EntryPoint>(dlsym(module, "OrtGetApiBase"));
        if (!entry) {
            failure = std::string(name) + " is not an ONNX Runtime";
            return;
        }
        base = entry();
        if (!base) failure = std::string(name) + " gave no API";
    });

    if (!base) error = failure;
    return base;
#endif
}

// The API in the version of our header, or null with the reason in error.
OrtApi const* ort_api(std::string& error) {
    OrtApiBase const* const base = ort_api_base(error);
    if (!base) return nullptr;
    OrtApi const* const api = base->GetApi(ORT_API_VERSION);
    if (!api) {
        char const* const version = base->GetVersionString();
        error = std::string("ONNX Runtime ") + (version ? version : "?")
            + " is too old, DeepCW needs 1.23 or newer";
    }
    return api;
}

// One ONNX Runtime environment per process (recommended by ORT; avoids
// re-registering the ONNX schemas for every decoder instance). Never released.
OrtEnv* shared_env(OrtApi const* api, std::string& error) {
    static std::once_flag once;
    static OrtEnv* env = nullptr;
    static std::string failure;

    std::call_once(once, [api]() {
        if (!api) {
            failure = "ONNX Runtime API is not available";
            return;
        }
        OrtStatus* status = api->CreateEnv(ORT_LOGGING_LEVEL_FATAL, "wsjtx-deepcw", &env);
        if (status) {
            char const* message = api->GetErrorMessage(status);
            failure = message ? message : "CreateEnv failed";
            api->ReleaseStatus(status);
            env = nullptr;
        }
    });

    if (!env) error = failure;
    return env;
}

} // namespace

struct Session::Impl {
    const OrtApi* api = nullptr;
    OrtEnv* env = nullptr;
    OrtSession* session = nullptr;
    OrtMemoryInfo* memory = nullptr;
    std::string input_name;
    std::string output_name;
    std::string last_error;

    ~Impl() { release(); }

    bool status_ok(OrtStatus* status, std::string& error) {
        if (!status) return true;
        const char* message = api ? api->GetErrorMessage(status) : nullptr;
        error = message ? message : "ONNX Runtime error";
        last_error = error;
        if (api) api->ReleaseStatus(status);
        return false;
    }

    void release() {
        if (!api) return;
        if (session) { api->ReleaseSession(session); session = nullptr; }
        if (memory) { api->ReleaseMemoryInfo(memory); memory = nullptr; }
        // The OrtEnv is shared process-wide and intentionally not released.
    }
};

Session::Session()
    : impl_(new Impl()) {
    impl_->api = ort_api(impl_->last_error);
}

Session::~Session() = default;

bool Session::valid() const {
    return impl_->session != nullptr;
}

bool Session::load(std::string const& model_path, int intra_threads, std::string& error) {
    Impl& impl = *impl_;
    if (!impl.api) {
        error = impl.last_error.empty() ? "ONNX Runtime API is not available"
                                        : impl.last_error;
        return false;
    }

    impl.env = shared_env(impl.api, error);
    if (!impl.env) return false;

    OrtStatus* status = nullptr;
    OrtSessionOptions* options = nullptr;
    status = impl.api->CreateSessionOptions(&options);
    if (!impl.status_ok(status, error)) return false;

    status = impl.api->SetIntraOpNumThreads(options, intra_threads > 0 ? intra_threads : 1);
    if (!impl.status_ok(status, error)) {
        impl.api->ReleaseSessionOptions(options);
        return false;
    }
    status = impl.api->SetSessionGraphOptimizationLevel(options, ORT_ENABLE_ALL);
    if (!impl.status_ok(status, error)) {
        impl.api->ReleaseSessionOptions(options);
        return false;
    }

#ifdef _WIN32
    // The path is UTF-8 (QString::toStdString). Copied byte by byte, a
    // folder with an umlaut in its name was not found.
    std::wstring const wide = widen(model_path);
    {
        static NullStreambuf null_buf;
        std::lock_guard<std::mutex> quiet(cerr_mutex());
        std::streambuf* old = std::cerr.rdbuf(&null_buf);
        status = impl.api->CreateSession(impl.env, wide.c_str(), options, &impl.session);
        std::cerr.rdbuf(old);
    }
#else
    {
        static NullStreambuf null_buf;
        std::lock_guard<std::mutex> quiet(cerr_mutex());
        std::streambuf* old = std::cerr.rdbuf(&null_buf);
        status = impl.api->CreateSession(impl.env, model_path.c_str(), options, &impl.session);
        std::cerr.rdbuf(old);
    }
#endif
    impl.api->ReleaseSessionOptions(options);
    if (!impl.status_ok(status, error)) return false;

    OrtAllocator* allocator = nullptr;
    status = impl.api->GetAllocatorWithDefaultOptions(&allocator);
    if (!impl.status_ok(status, error)) return false;

    char* input_name = nullptr;
    status = impl.api->SessionGetInputName(impl.session, 0, allocator, &input_name);
    if (!impl.status_ok(status, error)) return false;
    impl.input_name = input_name ? input_name : "";
    status = impl.api->AllocatorFree(allocator, input_name);
    if (!impl.status_ok(status, error)) return false;

    char* output_name = nullptr;
    status = impl.api->SessionGetOutputName(impl.session, 0, allocator, &output_name);
    if (!impl.status_ok(status, error)) return false;
    impl.output_name = output_name ? output_name : "";
    status = impl.api->AllocatorFree(allocator, output_name);
    if (!impl.status_ok(status, error)) return false;

    status = impl.api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &impl.memory);
    if (!impl.status_ok(status, error)) return false;

    return true;
}

bool Session::run(float const* spectrogram, int time, int bins,
                  std::vector<float>& log_probs, int& out_frames, int& classes,
                  std::string& error) {
    Impl& impl = *impl_;
    if (!impl.session || !impl.memory) {
        error = "DeepCW model is not loaded";
        return false;
    }
    if (!spectrogram || time <= 0 || bins <= 0) {
        error = "Empty spectrogram";
        return false;
    }

    const int64_t dims[4] = {1, 1, time, bins};
    const size_t element_count = static_cast<size_t>(time) * static_cast<size_t>(bins);
    const size_t bytes = element_count * sizeof(float);

    OrtValue* input = nullptr;
    OrtStatus* status = impl.api->CreateTensorWithDataAsOrtValue(
        impl.memory, const_cast<float*>(spectrogram), bytes, dims, 4,
        ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &input);
    if (!impl.status_ok(status, error)) return false;

    const char* input_names[1] = {impl.input_name.c_str()};
    const char* output_names[1] = {impl.output_name.c_str()};
    OrtValue* output = nullptr;
    status = impl.api->Run(impl.session, nullptr, input_names, &input, 1,
                           output_names, 1, &output);
    impl.api->ReleaseValue(input);
#ifdef _WIN32
    crash_guard().end();   // the first decode came back: no crash in ONNX Runtime
#endif
    if (!impl.status_ok(status, error)) return false;

    OrtTensorTypeAndShapeInfo* info = nullptr;
    status = impl.api->GetTensorTypeAndShape(output, &info);
    if (!impl.status_ok(status, error)) {
        impl.api->ReleaseValue(output);
        return false;
    }

    size_t dimensions = 0;
    status = impl.api->GetDimensionsCount(info, &dimensions);
    int64_t shape[3] = {1, 0, 0};
    size_t count = 0;
    if (impl.status_ok(status, error)) {
        if (dimensions >= 1 && dimensions <= 3) {
            status = impl.api->GetDimensions(info, shape, dimensions);
        }
        if (impl.status_ok(status, error)) {
            status = impl.api->GetTensorShapeElementCount(info, &count);
        }
    }
    impl.api->ReleaseTensorTypeAndShapeInfo(info);
    if (!impl.status_ok(status, error)) {
        impl.api->ReleaseValue(output);
        return false;
    }

    float* data = nullptr;
    status = impl.api->GetTensorMutableData(output, reinterpret_cast<void**>(&data));
    if (!impl.status_ok(status, error)) {
        impl.api->ReleaseValue(output);
        return false;
    }

    if (dimensions == 3) {
        out_frames = static_cast<int>(shape[1]);
        classes = static_cast<int>(shape[2]);
    } else {
        out_frames = 0;
        classes = 0;
    }
    if (out_frames <= 0 || classes <= 0
        || static_cast<size_t>(out_frames) * classes > count) {
        impl.api->ReleaseValue(output);
        error = "Unexpected model output shape";
        return false;
    }

    log_probs.assign(data, data + static_cast<size_t>(out_frames) * classes);
    impl.api->ReleaseValue(output);
    return true;
}

} // namespace DeepCw
} // namespace Cw
