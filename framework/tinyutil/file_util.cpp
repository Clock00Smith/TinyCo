#include "tinyutil/file_util.hpp"

#include <fstream>

namespace tinyutil {

int32_t FileUtil::ReadAll(const std::string& file_path, std::string& data,
                          size_t max_bytes) {
  data.clear();
  if (file_path.empty()) {
    return -1;
  }

  std::ifstream file(file_path, std::ios::in | std::ios::binary);
  if (!file.is_open()) {
    return -1;
  }

  char buf[64 * 1024];
  for (;;) {
    file.read(buf, sizeof(buf));
    const size_t got = static_cast<size_t>(file.gcount());
    if (got == 0) {
      break;
    }
    if (max_bytes != 0 && data.size() + got > max_bytes) {
      data.clear();
      return -2;
    }
    data.append(buf, got);
  }
  if (file.bad()) {
    data.clear();
    return -3;
  }
  return 0;
}

}  // namespace tinyutil
