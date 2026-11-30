#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "openember/hardware/result.hpp"
#include "openember/sensor/imu/installation.hpp"
#include "openember/sensor/uwb/driver_registry.hpp"

namespace openember::services::hardware_interface {

struct SerialDeviceConfig {
    std::string device;
    std::uint32_t baud_rate = 0;
    std::uint32_t rx_poll_wait_ms = 5;
};

struct EndpointConfig {
    std::string endpoint_id;
    std::string type;
    bool enabled = true;
    std::string mode = "mock";
    std::string driver;
    std::string topic;
    std::string command_topic;
    std::string state_topic;
    std::string frame_id;
    double publish_rate_hz = 1.0;
    std::uint64_t command_timeout_ms = 100;
    bool disabled_on_start = true;
    bool critical = false;
    std::string model;
    SerialDeviceConfig connection;
    sensor::ImuInstallation imu_installation;
    sensor::UwbDriverConfig uwb_driver;
    sensor::UwbConvention uwb_convention;
};

struct HardwareInterfaceConfig {
    std::string robot_id = "openember";
    std::string node_name = "hardware_interface";
    std::string instance_id = "hardware_interface";
    std::vector<EndpointConfig> endpoints;
};

HardwareInterfaceConfig DefaultMockConfig();
// For schema_version device files, an explicit filter validates only that type;
// other driver schemas remain the responsibility of their owning service.
openember::hardware::Result<HardwareInterfaceConfig> LoadConfigFromFile(
    const std::string& path, const std::string& device_type_filter = {});

}  // namespace openember::services::hardware_interface
