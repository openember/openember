#include "openember/board/client.hpp"
#include "openember/access.hpp"
#include "openember/link/options.hpp"
#include <stdexcept>
namespace openember::board {
Client::Client(const std::string &endpoint, const std::string &robot,
               const std::string &file) {
  if (endpoint.rfind("tcp/127.0.0.1:", 0) != 0)
    throw std::invalid_argument("Board RPC requires local Link");
  token_ =
      access::PrivateToken(file.empty() ? access::TokenPath("board") : file);
  RuntimeOptions o;
  o.robot_id = robot;
  o.link = link::LocalClientOptions();
  o.link.connect = endpoint;
  context_ = std::make_shared<Context>(o);
  if (!context_->Init())
    throw std::runtime_error("Board Link unavailable");
  node_ = std::make_shared<Node>(context_, "web_board_client");
  client_ = node_->CreateClient<Request, Reply>("/board/rpc");
}
Reply Client::Call(Request r) {
  r.set_token(token_);
  auto reply = client_.Call(r, std::chrono::milliseconds(700));
  if (!reply)
    throw std::runtime_error(
        "Board reply unavailable; writes are not automatically retried");
  return *reply;
}
} // namespace openember::board
