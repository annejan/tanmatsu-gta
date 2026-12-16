// The only file that uses the standard directory iterators. They hold a
// shared_ptr made inside libstdc++, so this file must be compiled with
// libstdc++'s own shared_ptr lock policy, also when the rest of the program
// selects another one (the ESP32-P4 build does).
#include "platform/DirectoryList.hpp"

namespace {
template <class Iterator>
std::vector<std::filesystem::path> collect(
    const std::filesystem::path& directory) {
    std::vector<std::filesystem::path> files;
    for (const std::filesystem::directory_entry& entry : Iterator(directory)) {
        if (entry.is_regular_file()) {
            files.push_back(entry.path());
        }
    }
    return files;
}
}  // namespace

std::vector<std::filesystem::path> listFiles(
    const std::filesystem::path& directory, bool recursive) {
    return recursive
               ? collect<std::filesystem::recursive_directory_iterator>(
                     directory)
               : collect<std::filesystem::directory_iterator>(directory);
}
