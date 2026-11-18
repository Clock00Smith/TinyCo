#include "tinyserver/mydriver.hpp"
#include <unistd.h>
int main() {
  auto mydriver = std::make_shared<tinyserver::MyDriver>("127.0.0.1", 8080);
  ;
  mydriver->Bind();
  mydriver->Listen();
  while (true) {
    int32_t res = mydriver->Update();
    if (res == 0) {
      usleep(1000);
    }
  }
  return 0;
}