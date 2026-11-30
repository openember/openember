#include "openember/hardware/timestamp.hpp"
#include "openember/init.hpp"
#include "openember/sensor/uwb/driver_registry.hpp"
#include "openember/services/hardware_interface/endpoint_registry.hpp"
#include "openember/services/hardware_interface/hardware_config.hpp"
#include "openember/services/hardware_interface/uwb_endpoint_factory.hpp"
#include <arpa/inet.h>
#include <atomic>
#include <cmath>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
#ifdef TEST_ONE1000
#include "fixtures.hpp"
#include "openember/sensor/one1000_uwb.hpp"
#endif
#include <condition_variable>
#include <fstream>
#include <iostream>
#include <mutex>
#include <thread>
namespace hi = openember::services::hardware_interface;
namespace hw = openember::hardware;
namespace s = openember::sensor;
using namespace std::chrono_literals;
void Check(bool value, const char *why) {
    if (!value)
        throw std::runtime_error(why);
}
std::string Listen() {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    Check(fd >= 0, "socket");
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t n = sizeof(addr);
    const bool ok = bind(fd, reinterpret_cast<sockaddr *>(&addr), n) == 0 &&
                    getsockname(fd, reinterpret_cast<sockaddr *>(&addr), &n) == 0;
    close(fd);
    Check(ok, "listen");
    return "tcp/127.0.0.1:" + std::to_string(ntohs(addr.sin_port));
}
struct Trace {
    std::atomic_int starts{0}, stops{0}, reads{0};
};
class Driver final : public s::IUwb {
  public:
    Driver(std::string mode, std::shared_ptr<Trace> t)
        : mode_(std::move(mode)), trace_(std::move(t)) {
        info_.sensor_id = "uwb0";
        info_.frame_id = "uwb_link";
    }
    const s::SensorInfo &Info() const override { return info_; }
    s::UwbCapabilities Capabilities() const override { return {}; }
    hw::DeviceStatus Status() const override {
        hw::DeviceStatus status;
        status.health = hw::HealthState::kOk;
        return status;
    }
    hw::Result<void> Start() override {
        ++trace_->starts;
        if (mode_ == "failure")
            return hw::Result<void>::Failure(
                hw::MakeError(hw::ErrorCode::kOpenFailed, "open failed"));
        return hw::Result<void>::Success();
    }
    void Stop() noexcept override {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopped_ = true;
        }
        ++trace_->stops;
        cv_.notify_all();
    }
    hw::Result<s::UwbSample> ReadSample(std::chrono::milliseconds timeout) override {
        ++trace_->reads;
        if (mode_ == "exception")
            throw std::runtime_error("read failure");
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait_for(lock, mode_ == "cancel" ? 5s : timeout, [&] { return stopped_; });
        return hw::Result<s::UwbSample>::Failure(hw::MakeError(
            stopped_ ? hw::ErrorCode::kNotRunning : hw::ErrorCode::kTimeout, "no sample"));
    }

  private:
    std::string mode_;
    std::shared_ptr<Trace> trace_;
    s::SensorInfo info_;
    std::mutex mutex_;
    std::condition_variable cv_;
    bool stopped_ = false;
};
void Configuration() {
    char path[] = "/tmp/openember-uwb-config-XXXXXX";
    const int fd = mkstemp(path);
    Check(fd >= 0, "temporary config");
    close(fd);
    const std::string valid = R"(schema_version: 1
robot_id: test
devices:
  uwb0:
    type: uwb
    driver: one1000
    protocol: one1000-v3
    model: ONE1000
    enabled: false
    mode: readonly
    frame_id: uwb_link
    connection: {device: /dev/nonexistent-uwb, baud_rate: 115200, rx_poll_wait_ms: 5}
    angles: {unit: degrees, azimuth_sign: -1, azimuth_offset_deg: 90}
    mounting:
      body_frame_id: base_link
      translation_sensor_in_body_m: [0, 0, 0]
      rotation_sensor_to_body_wxyz: [1, 0, 0, 0]
      revision: test-v1
)";
    const auto load = [&](const std::string &text) {
        {
            std::ofstream file(path);
            file << text;
        }
        return hi::LoadConfigFromFile(path);
    };
    try {
        const auto result = load(valid);
        Check(result.Ok() && result.Value().endpoints.size() == 1, "UWB device schema");
        const auto &config = result.Value().endpoints.front();
        Check(!config.enabled && config.uwb_driver.protocol == "one1000-v3" &&
                  config.uwb_driver.baud_rate == 115200 &&
                  config.uwb_convention.azimuth_sign == -1 &&
                  config.uwb_convention.revision == "test-v1" &&
                  config.topic == "/sensors/uwb/uwb0/observation",
              "UWB config values/defaults");
        for (const auto &replacement : {std::pair{"azimuth_sign: -1", "azimuth_sign: 0"},
                                        {"unit: degrees", "unit: radians"},
                                        {"mode: readonly", "mode: control"},
                                        {"one1000-v3", "guess-protocol"},
                                        {"model: ONE1000", "model: UT200-TD"},
                                        {"115200", "0"},
                                        {"rx_poll_wait_ms: 5", "rx_poll_wait_ms: 11"},
                                        {"/dev/nonexistent-uwb", "relative"},
                                        {"[1, 0, 0, 0]", "[2, 0, 0, 0]"},
                                        {"[0, 0, 0]", "[0, 0]"},
                                        {"base_link", "uwb_link"},
                                        {"azimuth_offset_deg: 90", "azimuth_offset_deg: .nan"}}) {
            auto text = valid;
            text.replace(text.find(replacement.first), std::string(replacement.first).size(),
                         replacement.second);
            Check(!load(text).Ok(), "invalid UWB config accepted");
        }
        Check(!load(valid + "    mystery: true\n").Ok(), "unknown UWB option accepted");
    } catch (...) {
        unlink(path);
        throw;
    }
    unlink(path);
}
int main() {
    try {
        Configuration();
        hi::EndpointConfig config;
        config.endpoint_id = "uwb0";
        config.type = "uwb";
        config.frame_id = "uwb_link";
        config.topic = "/test/uwb";
        auto trace = std::make_shared<Trace>();
        auto invalid = config;
        invalid.command_topic = "/command";
        auto endpoint =
            hi::MakeUwbEndpoint(invalid, {}, std::make_unique<Driver>("timeout", trace));
        Check(!endpoint->Configure() && trace->starts == 0, "command topic accepted");
        s::UwbSample original;
        original.sensor_id = "uwb0";
        original.frame_id = "uwb_link";
        original.stream_id = "tag-7";
        original.tag_id = "7";
        original.clock_domain = "receive-epoch";
        original.sequence = 8;
        original.receive_time_monotonic_ns = 1234;
        original.position_source = s::UwbPositionSource::kDeviceCartesian;
        original.position_m = {1, 2, 0};
        original.position_xy_valid = true;
        auto wire = hi::ToProto(original, {"owner", "instance", "robot", 999});
        Check(wire.metadata().receive_time_monotonic_ns() == 1234 &&
                  wire.metadata().sample_time_monotonic_ns() == 0 &&
                  wire.metadata().header().timestamp_unix_ns() == 999 && wire.position_xy_valid() &&
                  !wire.position_z_valid() && wire.position_m().y() == 2,
              "metadata/native XY lost");
        openember::RuntimeOptions options;
        options.link.profile = openember::link::Profile::kRouter;
        options.link.listen = Listen();
        openember::Init(options);
        {
            hi::EndpointContext context;
            context.node = openember::CreateNode("uwb_endpoint_test");
            for (const auto *mode : {"failure", "timeout", "exception", "cancel"}) {
                trace = std::make_shared<Trace>();
                endpoint =
                    hi::MakeUwbEndpoint(config, context, std::make_unique<Driver>(mode, trace));
                Check(endpoint->Configure(), "configure");
                const bool started = endpoint->Start();
                if (std::string(mode) == "failure")
                    Check(!started && trace->stops > 0, "start rollback");
                else {
                    Check(started, "start");
                    const auto end = std::chrono::steady_clock::now() + 2s;
                    while (std::chrono::steady_clock::now() < end) {
                        auto status = endpoint->Status();
                        if (status.timeout_count || status.state == hi::EndpointState::kError ||
                            (std::string(mode) == "cancel" && trace->reads))
                            break;
                        std::this_thread::sleep_for(5ms);
                    }
                    auto status = endpoint->Status();
                    Check(status.publish_count == 0, "timeout/exception replayed a sample");
                    if (std::string(mode) == "exception")
                        Check(status.state == hi::EndpointState::kError, "exception not contained");
                    else if (std::string(mode) == "timeout")
                        Check(status.timeout_count > 0, "timeout not diagnosed");
                    const auto begin = std::chrono::steady_clock::now();
                    endpoint->Stop();
                    endpoint->Stop();
                    Check(std::chrono::steady_clock::now() - begin < 500ms, "read cancellation");
                }
            }
            std::mutex mutex;
            std::condition_variable cv;
            int received = 0, serial_received = 0;
            auto sub = context.node->Subscribe<openember::msgs::sensor::v1::UwbObservation>(
                config.topic, [&](const auto &msg) {
                    if (msg.metadata().frame_id() == "uwb_link" && msg.range_valid() &&
                        msg.position_xy_valid() && msg.position_z_valid() &&
                        msg.metadata().receive_time_monotonic_ns() > 0 &&
                        msg.metadata().sample_time_monotonic_ns() == 0) {
                        std::lock_guard<std::mutex> lock(mutex);
                        ++received;
                        if (msg.metadata().clock_domain().find("one1000-") == 0 &&
                            std::abs(msg.range_m() - .419620484) < 1e-6)
                            ++serial_received;
                        cv.notify_all();
                    }
                });
            s::UwbDriverConfig driver_config;
            driver_config.sensor_id = config.endpoint_id;
            driver_config.frame_id = config.frame_id;
            config.driver = "mock";
            config.mode = "mock";
            config.uwb_driver = driver_config;
            endpoint = hi::BuiltinEndpointRegistry().Create(config, context);
            Check(endpoint->Configure() && endpoint->Start(), "mock endpoint start");
            {
                std::unique_lock<std::mutex> lock(mutex);
                Check(cv.wait_for(lock, 3s, [&] { return received > 1; }),
                      "Link observations missing");
            }
            endpoint->Stop();
#ifdef TEST_ONE1000
            // Actual UART bytes -> decoder -> IUwb -> HI -> serialized Link observation.
            const int master = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
            Check(master >= 0 && grantpt(master) == 0 && unlockpt(master) == 0, "end-to-end PTY");
            driver_config.driver = "one1000";
            driver_config.protocol = "one1000-v3";
            driver_config.model = "ONE1000";
            driver_config.device = ptsname(master);
            config.driver = "one1000";
            config.mode = "readonly";
            config.uwb_driver = driver_config;
            endpoint = hi::BuiltinEndpointRegistry().Create(config, context);
            Check(endpoint->Configure() && endpoint->Start(), "serial endpoint start");
            const auto bytes = fixtures::C5();
            Check(write(master, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()),
                  "UART fixture write");
            {
                std::unique_lock<std::mutex> lock(mutex);
                Check(cv.wait_for(lock, 2s, [&] { return serial_received > 0; }),
                      "UART to Link failed");
            }
            const auto until = std::chrono::steady_clock::now() + 1s;
            while (!endpoint->Status().publish_count && std::chrono::steady_clock::now() < until)
                std::this_thread::sleep_for(1ms);
            const auto count = endpoint->Status().publish_count;
            Check(write(master, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()),
                  "duplicate UART write");
            std::this_thread::sleep_for(150ms);
            Check(count == 1 && endpoint->Status().publish_count == count,
                  "cached UART sample republished");
            endpoint->Stop();
            close(master);
#endif
        }
        endpoint.reset();
        openember::Shutdown();
        std::cout << "UWB_ENDPOINT_OK\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        openember::Shutdown();
        return 1;
    }
}
