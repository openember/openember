#pragma once
#include "openember/context.hpp"
#include "openember/msgs/board/v1/board.pb.h"
#include "openember/node.hpp"
namespace openember::board {
using Request = openember::msgs::board::v1::BoardRequest;
using Reply = openember::msgs::board::v1::BoardReply;
class Client {
public:
  Client(const std::string &endpoint, const std::string &robot,
         const std::string &token_file = {});
  Reply Call(Request);

private:
  std::shared_ptr<Context> context_;
  std::shared_ptr<Node> node_;
  openember::Client<Request, Reply> client_;
  std::string token_;
};
} // namespace openember::board
