#pragma once
#include <cstdint>

#include "tinyserver/msg_context.hpp"

namespace tinyserver {

class Handler {
public:
    virtual ~Handler() {}

    // 在请求协程内被调用，可以直接调用 Co* 系列接口（内部 yield）。
    //   - 返回 0 且没有 Reply 过：框架补一个空成功包；
    //   - 返回非 0：框架回这个错误码（除非已经 Reply 过）；
    //   - 抛异常：框架回 kMsgErrInternal，协程正常结束，不会掀翻调度器。
    virtual int32_t OnMsg(MsgContext& ctx) = 0;
};

}  // namespace tinyserver
