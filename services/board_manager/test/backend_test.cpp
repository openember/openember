#include "board.hpp"
#include "openember/access.hpp"
#include "openember/logging/scoped.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>
extern int gpio_requests, gpio_writes;
void Check(bool ok, const char *why) {
  if (!ok)
    throw std::runtime_error(why);
}
std::uint64_t Now() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
int main(int argc, char **argv) {
  openember::logging::DeinitGuard guard;
  try {
    namespace b = openember::board;
    namespace fs = std::filesystem;
    Check(argc == 2, "profile required");
    auto config = b::LoadConfig(argv[1]);
    Check(config.gpio.size() == 4 && config.serial.size() == 7,
          "product board mapping");
    for (auto &g : config.gpio)
      g.chip = "/dev/gpiochip999";
    b::Manager manager(config, "robot", "host", "instance",
                       std::string(64, 'a'));
    auto s = manager.Latest();
    Check(gpio_requests == 4 && gpio_writes == 0,
          "startup should acquire each line once with initial value");
    for (auto &g : s.gpio().lines())
      Check(g.value_valid() && g.on(), "initial on readback");
    b::Request request;
    request.set_token(std::string(64, 'a'));
    request.set_operation("set_gpio");
    request.set_actor("maintainer");
    request.set_request_id("write-1");
    request.set_service_instance("instance");
    request.set_expires_monotonic_ns(Now() + 4000000000ULL);
    request.set_gpio_id("gpio_5v_1");
    request.set_on(false);
    Check(manager.Call(request).state() == "complete" && gpio_writes == 1,
          "write failed");
    Check(manager.Call(request).state() == "complete" && gpio_writes == 1,
          "same ID replay wrote again");
    auto changed = request;
    changed.set_on(true);
    Check(manager.Call(changed).state() == "failed" && gpio_writes == 1,
          "conflicting ID accepted");
    auto bad = request;
    bad.set_request_id("bad-token");
    bad.set_token("bad");
    Check(manager.Call(bad).state() == "failed" && gpio_writes == 1,
          "bad token accepted");
    bad = request;
    bad.set_request_id("expired");
    bad.set_expires_monotonic_ns(Now() - 1);
    Check(manager.Call(bad).state() == "failed", "expired request accepted");
    bad = request;
    bad.set_request_id("old-instance");
    bad.set_service_instance("old");
    Check(manager.Call(bad).state() == "failed", "old instance accepted");
    s = manager.Latest();
    Check(!s.gpio().lines(0).on(), "target readback");
    for (int i = 1; i < 4; ++i)
      Check(s.gpio().lines(i).on(), "unrelated supply changed");
    Check(gpio_requests == 4, "queries or switching released/reacquired GPIO");
    char tmp[] = "/tmp/ember-board-unit-XXXXXX";
    Check(mkdtemp(tmp), "mkdtemp");
    fs::path root(tmp);
    fs::create_directories(root / "sys/bus/usb/devices/1-2");
    std::ofstream(root / "sys/bus/usb/devices/1-2/idVendor") << "046d";
    std::ofstream(root / "sys/bus/usb/devices/1-2/idProduct") << "c21f";
    std::ofstream(root / "sys/bus/usb/devices/1-2/product")
        << "Wireless Gamepad F710";
    b::wire::UsbState usb;
    b::SampleUsb(usb, {(root / "proc").string(), (root / "sys").string()});
    Check(usb.observation().valid() && usb.devices_size() == 1 &&
              usb.devices(0).product() == "Wireless Gamepad F710",
          "USB discovery");
    fs::create_directories(root / "proc/123/fd");
    std::ofstream(root / "proc/123/comm") << "imu-owner";
    fs::create_symlink("/dev/null", root / "proc/123/fd/4");
    b::Config serial_config;
    serial_config.serial.push_back({"imu", "IMU", "/dev/null"});
    b::wire::SerialState serial;
    b::SampleSerial(serial_config, serial,
                    {(root / "proc").string(), (root / "sys").string()});
    Check(serial.ports(0).users_size() == 1 &&
              serial.ports(0).users(0).pid() == 123,
          "serial owner discovery");
    b::SampleSerial(serial_config, serial,
                    {(root / "missing").string(), (root / "sys").string()});
    Check(!serial.ports(0).users_complete(),
          "incomplete visibility reported idle");
    auto token_path = (root / "private/control.token").string();
    auto token = openember::access::PrivateToken(token_path, true);
    Check(token.size() == 64 &&
              openember::access::PrivateToken(token_path) == token,
          "private credential changed");
    chmod(token_path.c_str(), 0644);
    bool unsafe_rejected = false;
    try {
      openember::access::PrivateToken(token_path);
    } catch (...) {
      unsafe_rejected = true;
    }
    Check(unsafe_rejected, "publicly readable credential accepted");
    chmod(token_path.c_str(), 0600);
    fs::create_symlink(token_path, root / "token-link");
    unsafe_rejected = false;
    try {
      openember::access::PrivateToken((root / "token-link").string());
    } catch (...) {
      unsafe_rejected = true;
    }
    Check(unsafe_rejected, "credential symlink followed");
    std::vector<std::future<std::string>> creators;
    for (int i = 0; i < 8; ++i)
      creators.push_back(std::async(std::launch::async, [&] {
        return openember::access::PrivateToken(
            (root / "concurrent/control.token").string(), true);
      }));
    std::string shared;
    for (auto &future : creators) {
      auto value = future.get();
      if (shared.empty())
        shared = value;
      Check(value == shared,
            "concurrent starters published different credentials");
    }
    Check(openember::access::ResolveRole("root", "root") ==
              openember::access::Role::User,
          "root inferred maintainer");
    Check(openember::access::ResolveRole("nonexistent-ember-account", "root") ==
              openember::access::Role::User,
          "missing account privileged");
    std::ofstream(root / "bad.yaml")
        << "schema_version: 1\nboard_id: bad\ngpio:\n - {id: one, label: One, "
           "chip: /dev/gpiochip1, line: 2, default_on: true}\n - {id: two, "
           "label: Two, chip: /dev/gpiochip1, line: 2, default_on: true}\n";
    bool rejected = false;
    try {
      b::LoadConfig((root / "bad.yaml").string());
    } catch (...) {
      rejected = true;
    }
    Check(rejected, "duplicate physical line accepted");
    fs::remove_all(root);
    std::cout << "Board GPIO, authority, readback, inventory and credential "
                 "checks passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
