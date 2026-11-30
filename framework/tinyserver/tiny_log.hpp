#pragma once
#include <iostream>
#include <string>

namespace tinyserver {
class TinyLog {
 public:
  static TinyLog& getInstance() {
    thread_local TinyLog log_;
    return log_;
  }
  void Log(const std::string& name, const std::string& content, bool is_req){
    std::string final_str;
    if (is_req) {
        final_str = "[REQ] ";
    } else {
        final_str = "[RSP] ";
    }
    final_str += name + " | " + content ;
    if (!is_req) {
        final_str += "\n";
    }
    std::cout << final_str << std::endl;
  }

 private:
  TinyLog() = default;
};
}  // namespace tinyserver