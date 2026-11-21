#include "tinyserver/mydriver.hpp"
#include <iostream>
#include <unistd.h>

int main() {
  auto sch = std::make_shared<tinyco::Scheduler>();
  auto mydriver = std::make_shared<tinyserver::MyDriver>("127.0.0.1", 8080, *(sch.get()));
  ;
  mydriver->Bind();
  mydriver->Listen();
  while (true) {
    int handled_num = 0;
    handled_num += mydriver->Update();
    handled_num += sch->RunOnce();
    if (handled_num == 0) {
      usleep(1000);
    }
  }
  return 0;
}