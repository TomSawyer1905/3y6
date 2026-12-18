#pragma once

#include <string>
#include <string_view>

namespace FsHelpers {
inline std::string decodeUriEscapes(const std::string& path) { return path; }
inline std::string getFileNameWithoutExtension(const std::string& path) {
  const size_t start = path.find_last_of('/') + 1;
  return path.substr(start, path.find_last_of('.') - start);
}
inline std::string normalisePath(const std::string& path) { return path; }
inline bool hasTxtExtension(std::string_view name) { return name.ends_with(".txt"); }
inline bool hasMarkdownExtension(std::string_view name) { return name.ends_with(".md"); }
}  // namespace FsHelpers
