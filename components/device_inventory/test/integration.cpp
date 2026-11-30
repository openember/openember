// Copyright (c) 2026, OpenEmber Team. SPDX-License-Identifier: Apache-2.0
#include "openember/init.hpp"
#include "openember/link/options.hpp"
#include "openember/msgs/device/v1/device.pb.h"
#include "openember/node.hpp"
#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
namespace d = openember::msgs::device::v1;
using namespace std::chrono_literals;
int main(int argc, char **argv) {
  pid_t child = -1;
  const auto dir = "/tmp/oe-device-e2e-" + std::to_string(getpid());
  std::filesystem::create_directory(dir);
  try {
    if (argc != 2)
      throw std::runtime_error("manager executable required");
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(addr);
    if (bind(fd, reinterpret_cast<sockaddr *>(&addr), len) ||
        getsockname(fd, reinterpret_cast<sockaddr *>(&addr), &len))
      throw std::runtime_error("port");
    close(fd);
    const auto locator =
        "tcp/127.0.0.1:" + std::to_string(ntohs(addr.sin_port));
    {
      std::ofstream f(dir + "/owner.yaml");
      f << "devices: {}\n";
    }
    {
      std::ofstream f(dir + "/inventory.yaml");
      f << "schema_version: 1\nrobot_id: test\nmodel: test\npurpose: "
           "integration\nmodules:\n  imu:\n    endpoint_id: imu0\n    owner: "
           "imu_hi\n    config: owner.yaml\n    required: true\n    installed: "
           "true\n    check: {startup_timeout_ms: 500, state_stale_ms: 1500, "
           "sample_stale_ms: 300}\n  uwb:\n    endpoint_id: uwb0\n    owner: "
           "uwb_hi\n    config: absent.yaml\n    required: false\n    "
           "installed: false\nfeatures: {motion: [imu], follow: [imu, uwb]}\n";
    }
    child = fork();
    if (child == 0) {
      execl(argv[1], argv[1], "--config", (dir + "/inventory.yaml").c_str(),
            "--connect", locator.c_str(), nullptr);
      _exit(127);
    }
    openember::RuntimeOptions opts;
    opts.robot_id = "test";
    opts.link = openember::link::LocalRouterOptions();
    opts.link.listen = locator;
    openember::Init(opts);
    {
      auto node = openember::CreateNode("fixture");
      std::mutex mutex;
      d::DeviceInventorySnapshot last;
      auto sub = node->Subscribe<d::DeviceInventorySnapshot>(
          "/devices/inventory", [&](const auto &s) {
            std::lock_guard<std::mutex> lock(mutex);
            last = s;
          });
      auto pub = node->Advertise<d::DeviceState>("/devices/imu0/state");
      d::DeviceState state;
      auto *h = state.mutable_header();
      h->set_robot_id("test");
      h->set_source_node("imu_hi");
      h->set_source_instance("first");
      state.set_device_id("imu0");
      state.set_owner_start_time_unix_ns(100);
      state.set_availability(d::DEVICE_AVAILABILITY_ONLINE);
      state.set_observation_status_known(true);
      state.set_sample_observed(true);
      state.set_sample_valid(true);
      state.set_sample_sequence(1);
      std::uint64_t sequence = 0;
      auto wait = [&](const std::string &expected, bool publish) {
        auto end = std::chrono::steady_clock::now() + 6s;
        while (std::chrono::steady_clock::now() < end) {
          if (publish) {
            h->set_sequence(++sequence);
            if (expected == "available")
              state.set_sample_sequence(state.sample_sequence() + 1);
            pub.Publish(state);
          }
          {
            std::lock_guard<std::mutex> lock(mutex);
            if (last.devices_size() == 2 &&
                last.devices(0).state() == expected &&
                (expected != "available" ||
                 last.devices(0).owner_session() == h->source_instance())) {
              if (last.devices(1).state() != "not_installed")
                throw std::runtime_error("absent uwb not normal");
              return;
            }
          }
          std::this_thread::sleep_for(50ms);
        }
        throw std::runtime_error("timeout waiting for " + expected +
                                 " last=" + last.ShortDebugString());
      };
      wait("missing", false);
      wait("available", true);
      // New owner publications carrying the same sample cannot refresh
      // progress.
      wait("stale", true);
      // Starting a new owner session must invalidate the previous sample first.
      h->set_source_instance("second");
      state.set_owner_start_time_unix_ns(200);
      state.set_sample_sequence(1);
      sequence = 0;
      wait("available", true);
      auto client = node->CreateClient<d::DeviceQuery, d::DeviceQueryResponse>(
          "/devices/query");
      d::DeviceQuery req;
      req.mutable_header()->set_robot_id("test");
      req.set_include_state(true);
      auto result = client.Call(req, 2s);
      if (!result || result->inventory().devices_size() != 2 ||
          result->devices_size() != 2 || result->states_size() != 2)
        throw std::runtime_error("inventory query");
      bool follow_blocked = false;
      for (const auto &f : result->inventory().features())
        if (f.name() == "follow")
          follow_blocked = !f.observation_ready();
      if (!follow_blocked)
        throw std::runtime_error("absent UWB admitted follow");
    }
    kill(child, SIGTERM);
    int status = 0;
    waitpid(child, &status, 0);
    child = -1;
    openember::Shutdown();
    std::filesystem::remove_all(dir);
    std::cout << "inventory integration: missing, available, stagnant samples, "
                 "restart and query passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    if (child > 0) {
      kill(child, SIGTERM);
      waitpid(child, nullptr, 0);
    }
    openember::Shutdown();
    std::filesystem::remove_all(dir);
    return 1;
  }
}
