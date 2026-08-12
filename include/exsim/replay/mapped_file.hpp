#pragma once

#include <cstddef>
#include <string>

// A read-only whole-file mapping, which is all the replay walkers need: they
// scan the bytes once, front to back, and never write.
//
// On POSIX this is `itch::MmapFile` unchanged -- the same mmap + MADV_SEQUENTIAL
// path itch-orderbook already uses and tests. Windows has no <sys/mman.h>, so it
// gets the native equivalent here rather than a #ifdef inside itch-orderbook: the
// dependency stays a pure-POSIX repo, and the portability shim lives with the
// code that needs it.
#ifdef _WIN32

// windows.h defines `min`/`max` as macros, which breaks every `std::max<Qty>(...)`
// in the sim (fill/matching.hpp is the first casualty) because the explicit
// template argument makes the macro see two arguments and expand. NOMINMAX has to
// be defined before the include, so it lives here rather than in a build flag --
// a header that can't be included standalone is a trap for the next caller.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stdexcept>

namespace exsim::replay {

class MappedFile {
public:
    explicit MappedFile(const std::string& path) {
        file_ = ::CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (file_ == INVALID_HANDLE_VALUE) throw std::runtime_error("open failed: " + path);

        LARGE_INTEGER file_size{};
        if (!::GetFileSizeEx(file_, &file_size)) {
            ::CloseHandle(file_);
            throw std::runtime_error("GetFileSizeEx failed: " + path);
        }
        size_ = static_cast<std::size_t>(file_size.QuadPart);

        // CreateFileMapping rejects a zero-length file; an empty replay is a
        // valid (if useless) input, so report it as size 0 rather than throwing.
        if (size_ == 0) return;

        mapping_ = ::CreateFileMappingA(file_, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (mapping_ == nullptr) {
            ::CloseHandle(file_);
            throw std::runtime_error("CreateFileMapping failed: " + path);
        }
        data_ = static_cast<const unsigned char*>(::MapViewOfFile(mapping_, FILE_MAP_READ, 0, 0, 0));
        if (data_ == nullptr) {
            ::CloseHandle(mapping_);
            ::CloseHandle(file_);
            throw std::runtime_error("MapViewOfFile failed: " + path);
        }
    }

    ~MappedFile() {
        if (data_) ::UnmapViewOfFile(data_);
        if (mapping_) ::CloseHandle(mapping_);
        if (file_ != INVALID_HANDLE_VALUE) ::CloseHandle(file_);
    }

    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;

    const unsigned char* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }

private:
    HANDLE file_{INVALID_HANDLE_VALUE};
    HANDLE mapping_{nullptr};
    const unsigned char* data_{nullptr};
    std::size_t size_{0};
};

}  // namespace exsim::replay

#else  // POSIX

#include "itch/transport/mmap_file.hpp"

namespace exsim::replay {

using MappedFile = itch::MmapFile;

}  // namespace exsim::replay

#endif
