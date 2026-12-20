#pragma once
#include <cstdint>
namespace slg
{
   class GameComp {
    public:
    virtual ~GameComp() {}
    virtual void Tick() = 0;
    enum TickType {
      Normal = 0,
      Rare = 1,
    };
    protected:
    int64_t last_tick_ms_{0};
    TickType tick_type_{Normal};
   };
} // namespace slg
