// Copyright (c) 2026, OpenEmber Team. SPDX-License-Identifier: Apache-2.0
#include "launch_config.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <unistd.h>
void Check(bool ok, const char *why) {
  if (!ok)
    throw std::runtime_error(why);
}
void Write(const std::string &path, const std::string &text) {
  std::ofstream f(path);
  f << text;
}
int main() {
  const auto dir = "/tmp/oe-device-launch-" + std::to_string(getpid());
  std::filesystem::create_directory(dir);
  try {
    Write(dir + "/inventory.yaml",
          "schema_version: 1\nrobot_id: robot\nmodel: test\npurpose: "
          "bench\nmodules:\n  uwb:\n    endpoint_id: uwb0\n    owner: uwb_hi\n "
          "   required: false\n    installed: false\n    config: "
          "owner.yaml\nfeatures: {follow: [uwb]}\n");
    Write(dir + "/owner.yaml", "devices: {uwb0: {enabled: true, connection: "
                               "{device: /dev/absent}}}\n");
    const std::string launch =
        "runtime:\n  robot_id: robot\n  device_inventory: "
        "inventory.yaml\nnodes:\n  - name: manager\n    inventory_manager: "
        "true\n    command: /bin/echo\n  - name: uwb_hi\n    device_module: "
        "uwb\n    command: ${env:OE_ABSENT_UWB_PROGRAM}\n    args: [--config, "
        "'${device.config}']\n";
    Write(dir + "/launch.yaml", launch);
    auto c = openember::launch::LoadLaunchConfig(dir + "/launch.yaml", "/bin");
    Check(c.processes.size() == 1, "absent owner must not launch");
    Check(c.processes[0].args.size() == 2 &&
              c.processes[0].args[1] == dir + "/inventory.yaml",
          "manager gets same manifest");
    Write(dir + "/override.yaml",
          "schema_version: 1\nrobot_id: robot\nmodel: test\nmodules:\n  uwb:\n "
          "   installed: true\n");
    auto enabled = launch;
    enabled.replace(enabled.find("  device_inventory: inventory.yaml\n"),
                    std::string("  device_inventory: inventory.yaml\n").size(),
                    "  device_inventory: inventory.yaml\n  "
                    "device_inventory_override: override.yaml\n");
    setenv("OE_ABSENT_UWB_PROGRAM", "/bin/echo", 1);
    Write(dir + "/launch.yaml", enabled);
    c = openember::launch::LoadLaunchConfig(dir + "/launch.yaml", "/bin");
    Check(c.processes.size() == 2, "installed owner included");
    Check(c.processes[1].args[1] == dir + "/owner.yaml",
          "owner uses resolved instance config");
    Write(dir + "/override.yaml", "schema_version: 1\nrobot_id: "
                                  "robot\nmodel: test\nmodules: {uwb: {required: false}}\n");
    bool rejected = false;
    try {
      openember::launch::LoadLaunchConfig(dir + "/launch.yaml", "/bin");
    } catch (...) {
      rejected = true;
    }
    Check(rejected, "instance cannot override product requirement");
    Write(dir + "/launch.yaml",
          launch + "  - name: consumer\n    command: /bin/echo\n    "
                   "depends_on: [uwb_hi]\n");
    rejected = false;
    try {
      openember::launch::LoadLaunchConfig(dir + "/launch.yaml", "/bin");
    } catch (...) {
      rejected = true;
    }
    Check(rejected, "dependency on removed owner rejected");
    std::filesystem::remove_all(dir);
    std::cout << "inventory launch: conditional owners, shared configuration "
                 "and validation passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    std::filesystem::remove_all(dir);
    return 1;
  }
}
