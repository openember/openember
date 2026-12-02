#include "board.hpp"
#include "openember/access.hpp"
#include "openember/init.hpp"
#include "openember/launch.hpp"
#include "openember/logging/scoped.hpp"
#include "openember/msgs/node/v1/node.pb.h"
#include "openember/node.hpp"
#include <chrono>
#include <csignal>
#include <iostream>
#include <thread>
#include <unistd.h>
namespace {
volatile std::sig_atomic_t stop = 0;
void Stop(int) { stop = 1; }
} // namespace
int main(int argc, char **argv) {
  openember::logging::DeinitGuard guard;
  try {
    openember::logging::init_if_needed("board_manager");
    openember::logging::default_logger().info("initializing node");
    std::string config, robot, host, token_file,
        endpoint = "tcp/127.0.0.1:7447";
    for (int i = 1; i < argc; ++i) {
      std::string k = argv[i];
      if (k == "--help") {
        std::cout << "board_manager --config BOARD.yaml --robot ID --connect "
                     "LOCAL_ENDPOINT [--host-id ID] [--token-file PATH]\n";
        return 0;
      }
      if (++i == argc)
        throw std::invalid_argument("missing board argument");
      std::string v = argv[i];
      if (k == "--config")
        config = v;
      else if (k == "--robot")
        robot = v;
      else if (k == "--connect")
        endpoint = v;
      else if (k == "--host-id")
        host = v;
      else if (k == "--token-file")
        token_file = v;
      else
        throw std::invalid_argument("unknown board option");
    }
    if (config.empty() || robot.empty() || robot.size() > 127 ||
        endpoint.rfind("tcp/127.0.0.1:", 0) != 0)
      throw std::invalid_argument(
          "board config, robot and local Link required");
    if (host.empty()) {
      char name[128]{};
      if (gethostname(name, 127))
        throw std::runtime_error("hostname unavailable");
      host = name;
    }
    if (host.empty() || host.size() > 127)
      throw std::invalid_argument("invalid board host");
    auto profile = openember::board::LoadConfig(config);
    auto token = openember::access::PrivateToken(
        token_file.empty() ? openember::access::TokenPath("board") : token_file,
        true);
    std::signal(SIGINT, Stop);
    std::signal(SIGTERM, Stop);
    openember::RuntimeOptions options;
    options.robot_id = robot;
    options.link = openember::link::LocalClientOptions();
    options.link.connect = endpoint;
    openember::Init(options);
    auto node = openember::CreateNode("board_manager");
    auto instance = "board-" + std::to_string(openember::board::UnixMs()) +
                    "-" + std::to_string(getpid());
    auto manager = std::make_shared<openember::board::Manager>(
        std::move(profile), robot, host, instance, token);
    node->CreateService<openember::board::Request, openember::board::Reply>(
        "/board/rpc", [manager](const auto &r) { return manager->Call(r); });
    auto pub = node->Advertise<openember::board::Snapshot>("/board/state");
    auto info_pub = node->Advertise<openember::msgs::node::v1::NodeInfo>(
        "/nodes/board_manager/info");
    auto info = openember::msgs::node::v1::NodeInfo{};
    info.mutable_header()->set_robot_id(robot);
    info.mutable_header()->set_source_node("board_manager");
    info.mutable_header()->set_source_instance(instance);
    info.set_node_name("board_manager");
    info.set_instance_id(instance);
    info.set_process_name("board_manager");
    info.set_process_id(getpid());
    info.set_kind(openember::msgs::node::v1::NODE_KIND_SERVICE);
    info.set_version("0.1.0");
    info.set_start_time_unix_ns(openember::board::UnixMs() * 1000000);
    info.add_capabilities("board_resources");
    info.add_capabilities("gpio_control");
    if (!openember::launch::NotifyReady())
      throw std::runtime_error("board readiness failed");
    openember::logging::default_logger().info(
        "BOARD_MANAGER_READY board=" + manager->Latest().board_id() +
        " gpio_initialization_attempted=1");
    auto next_info = std::chrono::steady_clock::now();
    std::uint64_t published = 0;
    while (!stop && openember::Ok()) {
      manager->Poll();
      auto sample = manager->Latest();
      if (sample.header().sequence() != published) {
        (void)pub.Publish(sample);
        published = sample.header().sequence();
      }
      if (std::chrono::steady_clock::now() >= next_info) {
        *info.mutable_header() = sample.header();
        (void)info_pub.Publish(info);
        next_info = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    auto last = manager->Latest();
    last.set_online(false);
    (void)pub.Publish(last);
    // Release handles only at service shutdown; never actively switch supplies
    // off.
    openember::Shutdown();
    manager.reset();
    return 0;
  } catch (const std::exception &e) {
    openember::logging::default_logger().error(
        std::string("BOARD_MANAGER_ERROR ") + e.what());
    openember::Shutdown();
    return 1;
  }
}
