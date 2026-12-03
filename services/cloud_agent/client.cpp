#include "openember/cloud_agent/client.hpp"
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <stdexcept>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
namespace openember::cloud_agent {
namespace {
struct Socket {
  int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  ~Socket() {
    if (fd >= 0)
      ::close(fd);
  }
};
using Clock = std::chrono::steady_clock;
void Ready(int fd, short event, Clock::time_point deadline) {
  for (;;) {
    auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                         deadline - Clock::now())
                         .count();
    if (remaining <= 0)
      throw std::runtime_error(
          "Cloud Agent request timed out; outcome unknown");
    pollfd p{fd, event, 0};
    auto n = ::poll(&p, 1, static_cast<int>(remaining));
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      throw std::runtime_error("Cloud Agent unavailable or timed out");
    if (p.revents & (event | POLLHUP | POLLERR))
      return;
    throw std::runtime_error("Cloud Agent socket unavailable");
  }
}
} // namespace
Client::Client(std::string path) : socket_(std::move(path)) {
  if (socket_.empty() || socket_[0] != '/' ||
      socket_.size() >= sizeof(sockaddr_un::sun_path))
    throw std::invalid_argument("Absolute Cloud Agent socket path required");
}
nlohmann::json Client::Call(const std::string &operation,
                            const nlohmann::json &body) {
  if (operation != "status" && operation != "activate" &&
      operation != "start" && operation != "stop")
    throw std::invalid_argument("Unsupported Cloud Agent operation");
  const bool read = operation == "status";
  const auto payload = read ? std::string{} : body.dump();
  if (payload.size() > 4096)
    throw std::invalid_argument("Cloud Agent request too large");
  struct stat info {};
  if (::lstat(socket_.c_str(), &info) != 0 || !S_ISSOCK(info.st_mode) ||
      (info.st_mode & 0007))
    throw std::runtime_error("Private Cloud Agent socket unavailable");
  Socket s;
  if (s.fd < 0)
    throw std::runtime_error("Cloud Agent socket unavailable");
  auto deadline = Clock::now() + std::chrono::seconds(read ? 2 : 20);
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  std::memcpy(address.sun_path, socket_.c_str(), socket_.size() + 1);
  if (::connect(s.fd, reinterpret_cast<sockaddr *>(&address),
                sizeof(address)) != 0) {
    if (errno != EINPROGRESS)
      throw std::runtime_error("Cannot reach local Cloud Agent");
    Ready(s.fd, POLLOUT, deadline);
    int error = 0;
    socklen_t size = sizeof(error);
    if (::getsockopt(s.fd, SOL_SOCKET, SO_ERROR, &error, &size) != 0 || error)
      throw std::runtime_error("Cannot connect to local Cloud Agent");
  }
  auto request = std::string(read ? "GET" : "POST") + " /" + operation +
                 " HTTP/1.0\r\nHost: localhost\r\nConnection: "
                 "close\r\nContent-Type: application/json\r\nContent-Length: " +
                 std::to_string(payload.size()) + "\r\n\r\n" + payload;
  std::size_t sent = 0;
  while (sent < request.size()) {
    Ready(s.fd, POLLOUT, deadline);
    auto n = ::send(s.fd, request.data() + sent, request.size() - sent,
                    MSG_NOSIGNAL);
    if (n < 0 && (errno == EINTR || errno == EAGAIN))
      continue;
    if (n <= 0)
      throw std::runtime_error("Cloud Agent send failed; outcome unknown");
    sent += static_cast<std::size_t>(n);
  }
  std::string response;
  char buffer[4096];
  for (;;) {
    Ready(s.fd, POLLIN, deadline);
    auto n = ::recv(s.fd, buffer, sizeof(buffer), 0);
    if (n < 0 && (errno == EINTR || errno == EAGAIN))
      continue;
    if (n < 0)
      throw std::runtime_error(
          "Cloud Agent reply unavailable; outcome unknown");
    if (!n)
      break;
    response.append(buffer, static_cast<std::size_t>(n));
    if (response.size() > 65536)
      throw std::runtime_error("Cloud Agent reply too large");
  }
  auto separator = response.find("\r\n\r\n");
  if (separator == std::string::npos)
    throw std::runtime_error("Invalid Cloud Agent response");
  auto result =
      nlohmann::json::parse(response.substr(separator + 4), nullptr, false);
  if (!result.is_object() || !result.contains("ok") ||
      !result["ok"].is_boolean())
    throw std::runtime_error("Invalid Cloud Agent result");
  return result;
}
} // namespace openember::cloud_agent
