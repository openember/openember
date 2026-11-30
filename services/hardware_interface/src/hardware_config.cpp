#include "openember/services/hardware_interface/hardware_config.hpp"

#include <cstdint>
#include <cmath>
#include <stdexcept>
#include <unordered_set>
#include <utility>

#include <yaml-cpp/yaml.h>

namespace openember::services::hardware_interface {

namespace {

openember::hardware::Result<HardwareInterfaceConfig> ConfigError(
    const std::string& message) {
    return openember::hardware::Result<HardwareInterfaceConfig>::Failure(
        openember::hardware::MakeError(openember::hardware::ErrorCode::kInvalidConfig,
                                       message));
}

std::string EndpointPrefix(std::size_t index) {
    return "endpoints[" + std::to_string(index) + "]";
}

std::string RequiredString(const YAML::Node& node,
                           const char* key,
                           const std::string& prefix) {
    const auto value = node[key];
    if (!value || !value.IsScalar()) {
        throw std::runtime_error(prefix + "." + key + " is required");
    }
    auto text = value.as<std::string>();
    if (text.empty()) {
        throw std::runtime_error(prefix + "." + key + " must not be empty");
    }
    return text;
}

std::string OptionalString(const YAML::Node& node,
                           const char* key,
                           std::string fallback,
                           const std::string& prefix) {
    const auto value = node[key];
    if (!value) {
        return fallback;
    }
    if (!value.IsScalar()) {
        throw std::runtime_error(prefix + "." + key + " must be a scalar");
    }
    return value.as<std::string>();
}

bool OptionalBool(const YAML::Node& node,
                  const char* key,
                  bool fallback,
                  const std::string& prefix) {
    const auto value = node[key];
    if (!value) {
        return fallback;
    }
    if (!value.IsScalar()) {
        throw std::runtime_error(prefix + "." + key + " must be a boolean");
    }
    return value.as<bool>();
}

double OptionalDouble(const YAML::Node& node,
                      const char* key,
                      double fallback,
                      const std::string& prefix) {
    const auto value = node[key];
    if (!value) {
        return fallback;
    }
    if (!value.IsScalar()) {
        throw std::runtime_error(prefix + "." + key + " must be a number");
    }
    return value.as<double>();
}

std::uint64_t OptionalUint64(const YAML::Node& node,
                             const char* key,
                             std::uint64_t fallback,
                             const std::string& prefix) {
    const auto value = node[key];
    if (!value) {
        return fallback;
    }
    if (!value.IsScalar()) {
        throw std::runtime_error(prefix + "." + key + " must be an unsigned integer");
    }
    return value.as<std::uint64_t>();
}

std::string DefaultDriverFor(const std::string& type, const std::string& mode) {
    if (type=="uwb" && mode=="mock") return "mock";
    if (mode == "mock") {
        if (type == "imu") {
            return "mock_imu";
        }
        if (type == "temperature") {
            return "mock_temperature";
        }
        if (type == "gnss") {
            return "mock_gnss";
        }
        if (type == "joint_controller") {
            return "mock_joint_controller";
        }
        return "mock_" + type;
    }
    return type;
}

double DefaultRateFor(const std::string& type) {
    if (type == "uwb") return 20.0;
    if (type == "imu") {
        return 100.0;
    }
    if (type == "temperature") {
        return 2.0;
    }
    if (type == "gnss") {
        return 1.0;
    }
    if (type == "joint_controller") {
        return 100.0;
    }
    return 1.0;
}

std::string DefaultTopicFor(const std::string& type, const std::string& endpoint_id) {
    if (type == "uwb") return "/sensors/uwb/" + endpoint_id + "/observation";
    if (type == "imu") {
        return "/sensors/imu/" + endpoint_id + "/sample";
    }
    if (type == "temperature") {
        return "/sensors/temperature/" + endpoint_id + "/sample";
    }
    if (type == "gnss") {
        return "/sensors/gnss/" + endpoint_id + "/fix";
    }
    if (type == "joint_controller") {
        return "/actuators/joints/" + endpoint_id + "/state";
    }
    return "/hardware/" + type + "/" + endpoint_id;
}

std::string DefaultCommandTopicFor(const std::string& type,
                                   const std::string& endpoint_id) {
    if (type == "joint_controller") {
        return "/actuators/joints/" + endpoint_id + "/command";
    }
    return "";
}

void CheckKeys(const YAML::Node& node, std::initializer_list<const char*> keys,
               const std::string& prefix) {
    if (!node.IsMap()) throw std::runtime_error(prefix + " must be a map");
    std::unordered_set<std::string> allowed;
    for (const auto* key : keys) allowed.insert(key);
    std::unordered_set<std::string> seen;
    for (const auto& item : node) {
        const auto key = item.first.as<std::string>();
        if (!allowed.count(key)) throw std::runtime_error(prefix + "." + key + " is unknown");
        if (!seen.insert(key).second) throw std::runtime_error(prefix + "." + key + " is duplicated");
    }
}

void ParseUwb(EndpointConfig &out, const YAML::Node &node, const std::string &prefix) {
    if (node["orientation"])
        throw std::runtime_error(prefix + ": IMU orientation does not apply to UWB");
    auto &c = out.uwb_driver;
    c.driver = out.driver;
    c.sensor_id = out.endpoint_id;
    c.frame_id = out.frame_id;
    c.protocol = OptionalString(node, "protocol", out.mode == "mock" ? "mock" : "", prefix);
    c.model = OptionalString(node, "model", "", prefix);
    c.mock_rate_hz = out.publish_rate_hz;
    c.anchor_id = OptionalString(node, "anchor_id", "", prefix);
    if (const auto connection = node["connection"]) {
        CheckKeys(connection, {"device", "baud_rate", "rx_poll_wait_ms"}, prefix + ".connection");
        c.device = RequiredString(connection, "device", prefix);
        const auto baud = OptionalUint64(connection, "baud_rate", 115200, prefix),
                   poll = OptionalUint64(connection, "rx_poll_wait_ms", 5, prefix);
        if (baud > UINT32_MAX || poll < 1 || poll > 10)
            throw std::runtime_error(prefix + ": invalid UWB serial settings");
        c.baud_rate = static_cast<std::uint32_t>(baud);
        c.rx_poll_wait_ms = static_cast<std::uint32_t>(poll);
    }
    if ((out.mode == "mock" && (c.driver != "mock" || c.protocol != "mock" || !c.device.empty())) ||
        (out.mode != "mock" && out.mode != "readonly"))
        throw std::runtime_error(prefix + ": invalid UWB mode/driver combination");
    if (c.driver == "one1000") {
        if (out.mode != "readonly" || c.protocol != "one1000-v3" ||
            (c.model != "ONE1000" && c.model != "ONE1000-B1") || c.device.empty() ||
            c.device.front() != '/')
            throw std::runtime_error(prefix + ": invalid ONE1000 model/protocol/path");
        switch (c.baud_rate) {
        case 9600:
        case 19200:
        case 38400:
        case 57600:
        case 115200:
        case 230400:
        case 460800:
        case 921600:
            break;
        default:
            throw std::runtime_error(prefix + ": unsupported UWB baud rate");
        }
    }
    auto &a = out.uwb_convention;
    if (const auto angles = node["angles"]) {
        CheckKeys(angles,
                  {"unit", "azimuth_sign", "azimuth_offset_deg", "elevation_sign",
                   "elevation_offset_deg"},
                  prefix + ".angles");
        // Unit describes the protocol input, not the already normalized IUwb sample.
        const auto unit = OptionalString(angles, "unit", "degrees", prefix);
        if (unit != "degrees" && unit != "radians")
            throw std::runtime_error(prefix + ": invalid UWB input unit");
        if (c.driver == "one1000" && unit != "degrees")
            throw std::runtime_error(prefix + ": ONE1000 V3 wire angles are degrees");
        a.azimuth_sign = angles["azimuth_sign"] ? angles["azimuth_sign"].as<int>() : 1;
        a.elevation_sign = angles["elevation_sign"] ? angles["elevation_sign"].as<int>() : 1;
        a.azimuth_offset_deg = OptionalDouble(angles, "azimuth_offset_deg", 0, prefix);
        a.elevation_offset_deg = OptionalDouble(angles, "elevation_offset_deg", 0, prefix);
    }
    if (const auto mounting = node["mounting"]) {
        CheckKeys(mounting,
                  {"body_frame_id", "translation_sensor_in_body_m", "rotation_sensor_to_body_wxyz",
                   "revision"},
                  prefix + ".mounting");
        a.revision = RequiredString(mounting, "revision", prefix);
        if (RequiredString(mounting, "body_frame_id", prefix) == out.frame_id)
            throw std::runtime_error(prefix + ": UWB sensor/body frames must differ");
        const auto t = mounting["translation_sensor_in_body_m"],
                   q = mounting["rotation_sensor_to_body_wxyz"];
        if (!t.IsSequence() || t.size() != 3 || !q.IsSequence() || q.size() != 4)
            throw std::runtime_error(prefix + ": UWB xyz/wxyz lengths are invalid");
        double norm = 0;
        for (unsigned i = 0; i < 4; ++i) {
            const double v = q[i].as<double>();
            if (!std::isfinite(v))
                throw std::runtime_error(prefix + ": invalid quaternion");
            norm += v * v;
        }
        if (!std::isfinite(norm) || std::abs(norm - 1) > 1e-6)
            throw std::runtime_error(prefix + ": UWB requires a unit quaternion");
        for (unsigned i = 0; i < 3; ++i)
            if (!std::isfinite(t[i].as<double>()))
                throw std::runtime_error(prefix + ": invalid UWB translation");
    }
    sensor::ValidateUwbConvention(a);
    if (!out.command_topic.empty() || c.sensor_id.size() >= 64 || c.frame_id.size() >= 64 ||
        c.anchor_id.size() >= 64)
        throw std::runtime_error(prefix + ": UWB is read-only and uses bounded identifiers");
}

EndpointConfig ParseEndpoint(const YAML::Node& node, std::size_t index) {
    const auto prefix = EndpointPrefix(index);
    if (!node || !node.IsMap()) {
        throw std::runtime_error(prefix + " must be a map");
    }

    EndpointConfig config;
    config.endpoint_id = OptionalString(node, "id", "", prefix);
    config.endpoint_id =
        OptionalString(node, "endpoint_id", config.endpoint_id, prefix);
    if (config.endpoint_id.empty()) {
        throw std::runtime_error(prefix + ".id is required");
    }

    config.type = RequiredString(node, "type", prefix);
    config.enabled = OptionalBool(node, "enabled", true, prefix);
    config.mode = OptionalString(node, "mode", "mock", prefix);
    config.driver = OptionalString(
        node, "driver", DefaultDriverFor(config.type, config.mode), prefix);
    config.topic = OptionalString(
        node, "topic", DefaultTopicFor(config.type, config.endpoint_id), prefix);
    config.state_topic = OptionalString(node, "state_topic", config.topic, prefix);
    config.command_topic = OptionalString(
        node,
        "command_topic",
        DefaultCommandTopicFor(config.type, config.endpoint_id),
        prefix);
    config.frame_id =
        OptionalString(node, "frame_id", config.endpoint_id + "_link", prefix);
    config.publish_rate_hz =
        OptionalDouble(node, "publish_rate_hz", DefaultRateFor(config.type), prefix);
    config.command_timeout_ms =
        OptionalUint64(node, "command_timeout_ms", 100, prefix);
    config.disabled_on_start =
        OptionalBool(node, "disabled_on_start", true, prefix);
    config.critical = OptionalBool(node, "critical", false, prefix);

    if (config.mode.empty()) {
        throw std::runtime_error(prefix + ".mode must not be empty");
    }
    if (config.driver.empty()) {
        throw std::runtime_error(prefix + ".driver must not be empty");
    }
    if (config.topic.empty()) {
        throw std::runtime_error(prefix + ".topic must not be empty");
    }
    if (config.type == "joint_controller") {
        if (config.state_topic.empty()) {
            throw std::runtime_error(prefix + ".state_topic must not be empty");
        }
        if (config.command_topic.empty()) {
            throw std::runtime_error(prefix + ".command_topic must not be empty");
        }
        config.topic = config.state_topic;
    }
    if (!std::isfinite(config.publish_rate_hz) || config.publish_rate_hz <= 0.0) {
        throw std::runtime_error(prefix + ".publish_rate_hz must be > 0");
    }

    if (config.type=="uwb") ParseUwb(config,node,prefix);

    return config;
}

HardwareInterfaceConfig ParseDevices(const YAML::Node& root, const std::string& type_filter) {
    CheckKeys(root, {"schema_version", "robot_id", "devices"}, "device config");
    if (!root["schema_version"] || root["schema_version"].as<int>() != 1)
        throw std::runtime_error("device config.schema_version must be 1");
    HardwareInterfaceConfig config;
    config.robot_id = RequiredString(root, "robot_id", "device config");
    const auto devices = root["devices"];
    if (!devices || !devices.IsMap()) throw std::runtime_error("devices must be a map");
    std::unordered_set<std::string> ids;
    for (const auto& entry : devices) {
        const auto id = entry.first.as<std::string>();
        const auto node = entry.second;
        const auto prefix = "devices." + id;
        if (id.empty() || !ids.insert(id).second) throw std::runtime_error("empty or duplicate device id: " + id);
        // A driver-specific node validates only its selected device type. Other
        // types may have their own schema, validated by their owning service.
        if (!type_filter.empty() && RequiredString(node, "type", prefix) != type_filter) continue;
        CheckKeys(node, {"type", "driver", "model", "enabled", "mode", "topic", "frame_id",
                         "publish_rate_hz", "critical", "connection", "orientation", "mounting", "protocol", "anchor_id", "angles"}, prefix);
        if (node["type"].as<std::string>()!="uwb" && (node["protocol"] || node["anchor_id"] || node["angles"]))
            throw std::runtime_error(prefix+": UWB-only configuration on another device type");
        // Reuse the endpoint defaults and rate validation without exposing YAML in public APIs.
        auto endpoint_node = YAML::Clone(node);
        endpoint_node["id"] = id;
        auto endpoint = ParseEndpoint(endpoint_node, config.endpoints.size());
        if ((node["orientation"] || node["mounting"]) && endpoint.type!="uwb") {
            if (endpoint.type!="imu" || endpoint.driver!="yesense_readonly") throw std::runtime_error(prefix+": installation requires YESENSE IMU");
            const auto orientation=node["orientation"],mounting=node["mounting"];
            CheckKeys(orientation,{"convention","reference_frame_id"},prefix+".orientation");
            CheckKeys(mounting,{"body_frame_id","rotation_sensor_to_body_wxyz","revision"},prefix+".mounting");
            if (RequiredString(orientation,"convention",prefix)!="sensor_to_reference_z_up") throw std::runtime_error(prefix+": unsupported IMU convention");
            auto& c=endpoint.imu_installation; c.enabled=true; c.sensor_frame=endpoint.frame_id;
            c.reference_frame=RequiredString(orientation,"reference_frame_id",prefix); c.body_frame=RequiredString(mounting,"body_frame_id",prefix);
            c.revision=RequiredString(mounting,"revision",prefix);
            const auto q=mounting["rotation_sensor_to_body_wxyz"];
            if (!q || !q.IsSequence() || q.size()!=4) throw std::runtime_error(prefix+": installation quaternion requires four wxyz values");
            for (unsigned i=0;i<4;++i) c.sensor_to_body[i]=q[i].as<double>();
            sensor::ValidateImuInstallation(c);
        }
        endpoint.model = OptionalString(node, "model", "", prefix);
        if (const auto connection = node["connection"]) {
            CheckKeys(connection, {"device", "baud_rate", "rx_poll_wait_ms"}, prefix + ".connection");
            endpoint.connection.device = RequiredString(connection, "device", prefix + ".connection");
            const auto baud = OptionalUint64(connection, "baud_rate", 0, prefix);
            const auto poll = OptionalUint64(connection, "rx_poll_wait_ms", 5, prefix);
            if (baud > UINT32_MAX || poll < 1 || poll > 10)
                throw std::runtime_error(prefix + ": invalid baud_rate or rx_poll_wait_ms (1..10)");
            endpoint.connection.baud_rate = static_cast<std::uint32_t>(baud);
            endpoint.connection.rx_poll_wait_ms = static_cast<std::uint32_t>(poll);
        }
        if (endpoint.driver == "yesense_readonly") {
            if (endpoint.type != "imu" || endpoint.mode != "readonly" || endpoint.model != "YIS321")
                throw std::runtime_error(prefix + ": yesense_readonly requires type imu, mode readonly and model YIS321");
            if (endpoint.connection.device.empty() || endpoint.connection.device.front() != '/')
                throw std::runtime_error(prefix + ": an absolute connection.device is required");
            switch (endpoint.connection.baud_rate) {
            case 9600: case 19200: case 38400: case 57600: case 115200:
            case 76800: case 230400: case 460800: case 921600: break;
            default: throw std::runtime_error(prefix + ": explicit supported connection.baud_rate required");
            }
        }
        config.endpoints.push_back(std::move(endpoint));
    }
    return config;
}

}  // namespace

HardwareInterfaceConfig DefaultMockConfig() {
    HardwareInterfaceConfig config;

#if OPENEMBER_HARDWARE_ENDPOINT_IMU
    config.endpoints.push_back(EndpointConfig{
        "imu0",
        "imu",
        true,
        "mock",
        "mock_imu",
        "/sensors/imu/imu0/sample",
        "",
        "/sensors/imu/imu0/sample",
        "imu_link",
        100.0,
        100,
        true,
        false});
#endif

#if OPENEMBER_HARDWARE_ENDPOINT_TEMPERATURE
    config.endpoints.push_back(EndpointConfig{
        "temp0",
        "temperature",
        true,
        "mock",
        "mock_temperature",
        "/sensors/temperature/temp0/sample",
        "",
        "/sensors/temperature/temp0/sample",
        "temperature_link",
        2.0,
        100,
        true,
        false});
#endif

#if OPENEMBER_HARDWARE_ENDPOINT_GNSS
    config.endpoints.push_back(EndpointConfig{
        "gnss0",
        "gnss",
        true,
        "mock",
        "mock_gnss",
        "/sensors/gnss/gnss0/fix",
        "",
        "/sensors/gnss/gnss0/fix",
        "gnss_link",
        1.0,
        100,
        true,
        false});
#endif

#if OPENEMBER_HARDWARE_ENDPOINT_JOINT_CONTROLLER
    config.endpoints.push_back(EndpointConfig{
        "joint_controller0",
        "joint_controller",
        true,
        "mock",
        "mock_joint_controller",
        "/actuators/joints/joint_controller0/state",
        "/actuators/joints/joint_controller0/command",
        "/actuators/joints/joint_controller0/state",
        "base_link",
        100.0,
        100,
        true,
        false});
#endif

    return config;
}

openember::hardware::Result<HardwareInterfaceConfig> LoadConfigFromFile(
    const std::string& path, const std::string& device_type_filter) {
    if (path.empty()) {
        return ConfigError("config path must not be empty");
    }

    try {
        const auto root = YAML::LoadFile(path);
        if (!root || !root.IsMap()) {
            return ConfigError("hardware_interface config root must be a map");
        }

        if (root["devices"] || root["schema_version"])
            return openember::hardware::Result<HardwareInterfaceConfig>::Success(ParseDevices(root, device_type_filter));

        if (!device_type_filter.empty()) return ConfigError("device type selection requires schema_version device config");

        HardwareInterfaceConfig config;
        const auto app_node = root["hardware_interface"];
        if (app_node) {
            if (!app_node.IsMap()) {
                return ConfigError("hardware_interface must be a map");
            }
            config.robot_id =
                OptionalString(app_node, "robot_id", config.robot_id, "hardware_interface");
            config.node_name =
                OptionalString(app_node, "node_name", config.node_name, "hardware_interface");
            config.instance_id = OptionalString(
                app_node, "instance_id", config.instance_id, "hardware_interface");
        }

        auto endpoints = root["endpoints"];
        if (!endpoints && app_node) {
            endpoints = app_node["endpoints"];
        }
        if (!endpoints || !endpoints.IsSequence()) {
            return ConfigError("endpoints must be a sequence");
        }

        std::unordered_set<std::string> endpoint_ids;
        for (std::size_t i = 0; i < endpoints.size(); ++i) {
            auto endpoint = ParseEndpoint(endpoints[i], i);
            if (!endpoint_ids.insert(endpoint.endpoint_id).second) {
                return ConfigError("duplicate endpoint id: " + endpoint.endpoint_id);
            }
            config.endpoints.push_back(std::move(endpoint));
        }

        return openember::hardware::Result<HardwareInterfaceConfig>::Success(
            std::move(config));
    } catch (const YAML::Exception& e) {
        return ConfigError(std::string("failed to parse hardware_interface config: ") +
                           e.what());
    } catch (const std::exception& e) {
        return ConfigError(e.what());
    }
}

}  // namespace openember::services::hardware_interface
