// stdout_shared_memory.cpp
#include "stdout_shared_memory.h"
#include <cstring>


#ifdef _WIN32
    #include <windows.h>
#else
    #include <sys/mman.h>
    #include <sys/stat.h>
    #include <fcntl.h>
    #include <unistd.h>
    #include <errno.h>
    #include <codecvt>
	#include <QString>
	#include <QByteArray>
#endif

// The ring only joins the decoder thread and the GUI thread of THIS process,
// so the mapping is anonymous. A named one ("MAP65_STDOUT_MAPPING") was one
// object shared by every MAP65/EME65 instance on the machine: a second
// instance reset its header and the two decoders wrote into, and the two
// readers drained, the same ring -- identical "junk" lines in both windows,
// or lines missing from one (SM4GGC, two receivers, 2026-10-12).
StdoutSharedMemory::StdoutSharedMemory(const std::wstring & /*mappingName*/,
                                       std::size_t totalBytes)
    : handle_(nullptr), view_(nullptr), sizeBytes_(totalBytes)
{
#ifdef _WIN32
    ULONGLONG size64 = static_cast<ULONGLONG>(totalBytes);

    HANDLE hMap = ::CreateFileMappingW(
        INVALID_HANDLE_VALUE,
        nullptr,
        PAGE_READWRITE,
        static_cast<DWORD>(size64 >> 32),
        static_cast<DWORD>(size64 & 0xFFFFFFFFULL),
        nullptr                          // anonymous: invisible to other processes
    );

    if (!hMap)
        throw std::runtime_error("CreateFileMappingW failed");

    void* view = ::MapViewOfFile(
        hMap,
        FILE_MAP_ALL_ACCESS,
        0, 0,
        static_cast<SIZE_T>(totalBytes)
    );

    if (!view) {
        ::CloseHandle(hMap);
        throw std::runtime_error("MapViewOfFile failed");
    }

    handle_ = hMap;
    view_   = view;

#else
    // Anonymous shared pages: no name, no /dev/shm object, nothing another
    // process can open (the old shm_open name was unlinked and re-created by
    // every new instance).
    void* view = mmap(nullptr, totalBytes,
                      PROT_READ | PROT_WRITE,
                      MAP_SHARED | MAP_ANONYMOUS, -1, 0);

    if (view == MAP_FAILED) {
        int err = errno;
        throw std::runtime_error("mmap failed, errno=" + std::to_string(err));
    }

    handle_ = nullptr;                   // no descriptor to close
    view_   = view;
#endif


    // Initialize header
    auto* region = getRegion();
    region->header.version    = 1;
    region->header.writeIndex = 0;
    region->header.dataSize   = 0;
    region->header.seq        = 0;
}

StdoutSharedMemory::~StdoutSharedMemory()
{
#ifdef _WIN32
    if (view_) {
        ::UnmapViewOfFile(view_);
        view_ = nullptr;
    }
    if (handle_) {
        ::CloseHandle((HANDLE)handle_);
        handle_ = nullptr;
    }
#else
    if (view_) {
        munmap(view_, sizeBytes_);
        view_ = nullptr;
    }
    if (handle_) {
        int fd = static_cast<int>(reinterpret_cast<intptr_t>(handle_));
        close(fd);
        handle_ = nullptr;
    }
#endif
}

StdoutSharedMemory::StdoutSharedMemory(StdoutSharedMemory&& other) noexcept
    : handle_(other.handle_), view_(other.view_), sizeBytes_(other.sizeBytes_)
{
    other.handle_ = nullptr;
    other.view_   = nullptr;
    other.sizeBytes_ = 0;
}

StdoutSharedMemory& StdoutSharedMemory::operator=(StdoutSharedMemory&& other) noexcept
{
    if (this != &other) {
        this->~StdoutSharedMemory();
        handle_ = other.handle_;
        view_   = other.view_;
        sizeBytes_ = other.sizeBytes_;
        other.handle_ = nullptr;
        other.view_   = nullptr;
        other.sizeBytes_ = 0;
    }
    return *this;
}
