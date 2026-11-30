#pragma once

#include <cstdint>
#include <string>

namespace tinyutil {
class FileUtil {
 public:
  static int32_t ReadAll(const std::string& file_path, std::string& data,
                         size_t max_bytes = 0);
};
}  // namespace tinyutil
