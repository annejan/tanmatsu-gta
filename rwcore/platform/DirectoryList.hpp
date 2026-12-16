#ifndef _LIBRW_DIRECTORYLIST_HPP_
#define _LIBRW_DIRECTORYLIST_HPP_

#include <filesystem>
#include <vector>

/// The regular files in a directory, or in the whole tree under it.
/// Throws std::filesystem::filesystem_error like the standard iterators.
std::vector<std::filesystem::path> listFiles(
    const std::filesystem::path& directory, bool recursive);

#endif
