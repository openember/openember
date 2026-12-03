#pragma once
#include <chrono>
#include <nlohmann/json.hpp>
#include <string>
namespace openember::cloud_agent {
// Private local API only. Call from a worker, never an HTTP event loop.
class Client {
public:
  explicit Client(std::string socket = "/run/robotsboard-device/control.sock");
  nlohmann::json Call(const std::string &operation,
                      const nlohmann::json &body = nlohmann::json::object());

private:
  std::string socket_;
};
} // namespace openember::cloud_agent
