#ifndef _LIBRW_FILEHANDLE_HPP_
#define _LIBRW_FILEHANDLE_HPP_

#include <cstddef>
#include <memory>
#ifdef RW_TANMATSU
#include <cstdlib>
#include <new>
#endif

/// Memory to read a file into; not cleared.
inline std::unique_ptr<char[]> makeFileBuffer(size_t size) {
#ifdef RW_TANMATSU
    // The SD controller writes only to memory on a cache line. For any other
    // the driver reads one sector of 512 bytes per command, seven times
    // slower. On ESP-IDF delete[] frees what aligned_alloc() gives.
    constexpr size_t kLine = 128;
    void* memory = std::aligned_alloc(kLine, (size + kLine) & ~(kLine - 1));
    if (!memory) throw std::bad_alloc();
    return std::unique_ptr<char[]>(static_cast<char*>(memory));
#else
    return std::unique_ptr<char[]>(new char[size]);
#endif
}

/**
 * @brief Contains a pointer to a file's contents.
 */
struct FileContentsInfo {
    std::unique_ptr<char[]> data;
    size_t length;

    FileContentsInfo(std::unique_ptr<char[]> mem, size_t len)
        : data(std::move(mem)), length(len) {
    }

    FileContentsInfo(FileContentsInfo&& info)
        : data(std::move(info.data)), length(info.length) {
        info.data = nullptr;
    }

    FileContentsInfo(FileContentsInfo& info) = delete;
    FileContentsInfo& operator=(FileContentsInfo& info) = delete;

    ~FileContentsInfo() = default;
};

#endif
