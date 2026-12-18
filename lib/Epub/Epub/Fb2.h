#pragma once

#include <cstddef>
#include <string>

class BookMetadataCache;

namespace Fb2 {
bool readMetadata(const std::string& path, std::string& title, std::string& author);
bool buildCache(const std::string& path, const std::string& cachePath, BookMetadataCache& cache);
bool hasCompleteCache(const std::string& cachePath);
void invalidateCache(const std::string& cachePath);
bool chapterSize(const std::string& cachePath, const std::string& href, size_t* size);
}  // namespace Fb2
