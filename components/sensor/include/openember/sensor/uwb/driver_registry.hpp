#pragma once
#include "openember/sensor/uwb.hpp"
#include <functional>
#include <map>
#include <memory>
#include <vector>
namespace openember::sensor {
struct UwbDriverConfig {
    std::string driver = "mock", protocol = "mock", model, device;
    std::string sensor_id = "uwb0", frame_id = "uwb_link", anchor_id;
    std::uint32_t baud_rate = 115200, rx_poll_wait_ms = 5;
    double mock_rate_hz = 20;
};
class UwbDriverRegistry {
  public:
    using Factory = std::function<std::unique_ptr<IUwb>(const UwbDriverConfig &)>;
    void Register(std::string name, Factory factory);
    std::unique_ptr<IUwb> Create(const UwbDriverConfig &config) const;
    std::vector<std::string> Drivers() const;

  private:
    std::map<std::string, Factory> factories_;
};
UwbDriverRegistry BuiltinUwbDrivers();
} // namespace openember::sensor
