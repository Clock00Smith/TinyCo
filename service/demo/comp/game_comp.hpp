#pragma once
#include <cstdint>
namespace demo
{
   class GameComp {

    public:
    virtual ~GameComp() {}
    virtual void Tick() = 0;
    protected:
    int32_t last_tick_{0};
   };
} // namespace demo
