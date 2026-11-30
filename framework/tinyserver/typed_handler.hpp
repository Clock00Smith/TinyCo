#pragma once
#include <google/protobuf/util/json_util.h>
#include "tinyserver/handler.hpp"
namespace tinyserver {
class JsonCodec {
 public:
  template <typename MsgT>
  static bool Decode(const std::string& data, MsgT* msg) {
    return google::protobuf::util::JsonStringToMessage(data, msg).ok();
  }

  template <typename MsgT>
  static bool Encode(const MsgT& msg, std::string* data) {
    // 怎么每个项目的前端都有这个问题
    // int64的，后面改下客户端算了
    google::protobuf::util::JsonPrintOptions opts;
    opts.always_print_primitive_fields = true;
    return google::protobuf::util::MessageToJsonString(msg, data, opts).ok();
  }
};

class BinaryCodec {
 public:
  template <typename MsgT>
  static bool Decode(const std::string& data, MsgT* msg) {
    return msg->ParseFromArray(data.data(), static_cast<int>(data.size()));
  }
  template <typename MsgT>
  static bool Encode(const MsgT& msg, std::string* data) {
    return msg->SerializeToString(data);
  }
};

template <typename ReqT, typename ResT>
class ProtoHandler {
 public:
  using Req = ReqT;
  using Res = ResT;
  virtual ~ProtoHandler() = default;
  virtual int32_t Handle(MsgContext& ctx, const ReqT& req, ResT& res) = 0;
};

template <typename HandlerT, typename Codec>
class ProtoHandlerAdaptor : public Handler {
 public:
  explicit ProtoHandlerAdaptor(std::shared_ptr<HandlerT> handler_impl) : impl_(std::move(handler_impl)) {}
  int32_t OnMsg(MsgContext& ctx) override {
    typename HandlerT::Req req;
    if (!Codec::Decode(ctx.msg().body, &req)) {
      return ctx.Reply(kMsgErrBadRequest, "");
    }

    typename HandlerT::Res res;
    int32_t ret = impl_->Handle(ctx, req, res);
    if (ctx.replied()) {
      return ret;
    }

    std::string data;
    if (!Codec::Encode(res, &data)) {
      return ctx.Reply(tinyserver::kMsgErrInternal, "");
    }
    return ctx.Reply(tinyserver::kMsgOk, data);
  }

 private:
  std::shared_ptr<HandlerT> impl_;
};

template <typename HandlerT, typename Codec>
std::shared_ptr<tinyserver::Handler> MakeProtoHandler(std::shared_ptr<HandlerT> impl) {
  return std::make_shared<ProtoHandlerAdaptor<HandlerT, Codec>>(std::move(impl));
}

template <typename HandlerT>
std::shared_ptr<tinyserver::Handler> MakeJsonHandler(std::shared_ptr<HandlerT> impl) {
  return std::make_shared<ProtoHandlerAdaptor<HandlerT, JsonCodec>>(std::move(impl));
}
}  // namespace tinyserver