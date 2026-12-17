#include "platform/FileIndex.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>

#include "platform/DirectoryList.hpp"
#include "platform/FileHandle.hpp"
#include "platform/ReadAhead.hpp"
#include "rw/StreamTimes.hpp"
#include "rw/debug.hpp"

std::string FileIndex::normalizeFilePath(const std::string &filePath) {
    std::string path(filePath);
    std::transform(path.begin(), path.end(), path.begin(), [](char c) {
        if (c == '\\') {
            return '/';
        }
        return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    });
    return path;
}

void FileIndex::indexTree(const std::filesystem::path &path) {
    // Remove the trailing "/" or "/." from base_path. Boost 1.66 and c++17 have different lexically_relative behavior.
    std::filesystem::path basePath = (path / ".").lexically_normal();
    basePath = basePath.parent_path();

    for (const std::filesystem::path &path : listFiles(basePath, true)) {
        auto relPath = path.lexically_relative(basePath);
        std::string relPathName = normalizeFilePath(relPath.string());
        indexedData_[relPathName] = {IndexedDataType::FILE, path.string(), "", 0};

        auto filename = normalizeFilePath(path.filename().string());
        indexedData_[filename] = {IndexedDataType::FILE, path.string(), "", 0};
    }
}

const FileIndex::IndexedData *FileIndex::getIndexedDataAt(const std::string &filePath) const {
    auto normPath = normalizeFilePath(filePath);
    return &indexedData_.at(normPath);
}

std::filesystem::path FileIndex::findFilePath(const std::string &filePath) const {
    return getIndexedDataAt(filePath)->path;
}

FileContentsInfo FileIndex::openFileRaw(const std::string &filePath) const {
    const auto *indexData = getIndexedDataAt(filePath);
    std::ifstream dfile(indexData->path, std::ios::binary);
    if (!dfile.is_open()) {
        throw std::runtime_error("Unable to open file: " + filePath);
    }

#ifdef RW_DEBUG
    if (indexData->type != IndexedDataType::FILE) {
        RW_MESSAGE("Reading raw data from archive \"" << filePath << "\"");
    }
#endif

    dfile.seekg(0, std::ios::end);
    auto length = dfile.tellg();
    dfile.seekg(0);
    auto data = makeFileBuffer(length);
    dfile.read(data.get(), length);

    return {std::move(data), static_cast<size_t>(length)};
}

void FileIndex::indexArchive(const std::string &archive) {
    std::filesystem::path path = findFilePath(archive);

    LoaderIMG& img = loaders_[path.string()];
    if (!img.load(path.string())) {
        throw std::runtime_error("Failed to load IMG archive: " + path.string());
    }

    for (size_t i = 0; i < img.getAssetCount(); ++i) {
        auto &asset = img.getAssetInfoByIndex(i);

        if (asset.size == 0) continue;

        std::string assetName = normalizeFilePath(asset.name);

        auto& indexed = indexedData_[assetName];
        if (indexed.type == IndexedDataType::ARCHIVE && indexed.path == path.string()) {
            continue;  // of two with one name, the first counts
        }
        indexed = {IndexedDataType::ARCHIVE, path.string(), asset.name, i};
    }
}

FileContentsInfo FileIndex::openFile(const std::string &filePath) {
    auto cleanFilePath = normalizeFilePath(filePath);
    auto indexedDataPos = indexedData_.find(cleanFilePath);

    if (indexedDataPos == indexedData_.end()) {
        return {nullptr, 0};
    }

    const auto &indexedData = indexedDataPos->second;

    StreamTimes::Scope time(StreamTimes::Read);
    std::unique_ptr<char[]> data = nullptr;
    size_t length = 0;

    if (indexedData.type == IndexedDataType::ARCHIVE) {
        auto loaderPos = loaders_.find(indexedData.path);
        if (loaderPos == loaders_.end()) {
            throw std::runtime_error("IMG archive not indexed: " + indexedData.path);
        }

        auto& loader = loaderPos->second;
        const auto& file = loader.getAssetInfoByIndex(indexedData.assetIndex);
        length = file.size * 2048;
        data = ReadAhead::get().take(indexedData.path, size_t(file.offset) * 2048, length).memory;
        if (!data) {
            data = loader.loadToMemory(file);
        }
    } else {
        std::ifstream dfile(indexedData.path, std::ios::binary);
        if (!dfile.is_open()) {
            throw std::runtime_error("Unable to open file: " + indexedData.path);
        }

        dfile.seekg(0, std::ios::end);
        length = dfile.tellg();
        dfile.seekg(0);
        data = makeFileBuffer(length);
        dfile.read(data.get(), length);
    }

    ++StreamTimes::get().loads;
    StreamTimes::get().bytes += length;
    return {std::move(data), length};
}

bool FileIndex::readAhead(const std::string &filePath) const {
    const auto pos = indexedData_.find(normalizeFilePath(filePath));
    if (pos == indexedData_.end() || pos->second.type != IndexedDataType::ARCHIVE) {
        return true;
    }
    const auto loader = loaders_.find(pos->second.path);
    if (loader == loaders_.end()) {
        return true;
    }
    const auto &file = loader->second.getAssetInfoByIndex(pos->second.assetIndex);
    return ReadAhead::get().ready(pos->second.path, size_t(file.offset) * 2048,
                                  size_t(file.size) * 2048);
}
