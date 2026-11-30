#include "openember/sensor/uwb/driver_registry.hpp"
#include "openember/hardware/timestamp.hpp"
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#ifdef OPENEMBER_UWB_ONE1000
#include "openember/sensor/one1000_uwb.hpp"
#endif
namespace openember::sensor {
namespace hw = hardware;
namespace {
class MockUwb final : public IUwb {
  public:
    explicit MockUwb(const UwbDriverConfig &c) : rate_(c.mock_rate_hz) {
        if (!c.device.empty() || c.protocol != "mock" || !std::isfinite(rate_) || rate_ < 1 ||
            rate_ > 1000)
            throw std::invalid_argument(
                "mock UWB requires mock protocol, no serial device and 1..1000 Hz");
        info_.sensor_id = c.sensor_id;
        info_.frame_id = c.frame_id;
        info_.driver = "mock";
        info_.name = "Mock UWB";
        info_.type = SensorType::kUwb;
        info_.bus_type = SensorBusType::kVirtual;
    }
    const SensorInfo &Info() const override { return info_; }
    UwbCapabilities Capabilities() const override {
        return {true, true, true, false, false, false};
    }
    hw::DeviceStatus Status() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return status_;
    }
    hw::Result<void> Start() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!stopped_)
            return hw::Result<void>::Success();
        stopped_ = false;
        sequence_ = 0;
        next_ = std::chrono::steady_clock::now();
        domain_ = "mock-uwb-" + std::to_string(hw::SteadyTimeNs());
        status_.availability = hw::DeviceAvailability::kOnline;
        status_.health = hw::HealthState::kOk;
        status_.message = "mock UWB";
        return hw::Result<void>::Success();
    }
    void Stop() noexcept override {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopped_ = true;
            status_.availability = hw::DeviceAvailability::kOffline;
        }
        cv_.notify_all();
    }
    hw::Result<UwbSample> ReadSample(std::chrono::milliseconds timeout) override {
        using R = hw::Result<UwbSample>;
        if (timeout.count() < 0 || timeout > std::chrono::seconds(60))
            return R::Failure(hw::MakeError(hw::ErrorCode::kInvalidConfig, "invalid timeout"));
        std::unique_lock<std::mutex> lock(mutex_);
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        cv_.wait_until(lock, std::min(deadline, next_), [&] { return stopped_; });
        if (stopped_)
            return R::Failure(hw::MakeError(hw::ErrorCode::kNotRunning, "stopped"));
        const auto now = std::chrono::steady_clock::now();
        if (now < next_)
            return R::Failure(hw::MakeError(hw::ErrorCode::kTimeout, "awaiting sample"));
        next_ = now + std::chrono::microseconds(static_cast<std::int64_t>(1000000 / rate_));
        UwbSample s;
        s.sensor_id = info_.sensor_id;
        s.frame_id = info_.frame_id;
        s.anchor_id = "mock-anchor";
        s.tag_id = "mock-tag";
        s.stream_id = "tag/mock-tag";
        s.clock_domain = domain_;
        s.sequence = ++sequence_;
        s.receive_time_monotonic_ns = hw::SteadyTimeNs();
        s.range_m = 1;
        s.range_valid = s.azimuth_valid = s.elevation_valid = true;
        status_.sequence = s.sequence;
        return R::Success(std::move(s));
    }

  private:
    SensorInfo info_;
    double rate_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool stopped_ = true;
    std::uint64_t sequence_ = 0;
    std::string domain_;
    hw::DeviceStatus status_;
    std::chrono::steady_clock::time_point next_;
};
} // namespace
void UwbDriverRegistry::Register(std::string name, Factory factory) {
    if (name.empty() || !factory || !factories_.emplace(std::move(name), std::move(factory)).second)
        throw std::invalid_argument("invalid/duplicate UWB driver registration");
}
std::unique_ptr<IUwb> UwbDriverRegistry::Create(const UwbDriverConfig &c) const {
    if (c.sensor_id.empty() || c.sensor_id.size() >= 64 || c.frame_id.empty() ||
        c.frame_id.size() >= 64 || c.anchor_id.size() >= 64)
        throw std::invalid_argument("invalid UWB identity/frame");
    const auto it = factories_.find(c.driver);
    if (it == factories_.end())
        throw std::invalid_argument("UWB driver not built: " + c.driver);
    auto result = it->second(c);
    if (!result)
        throw std::runtime_error("UWB factory returned null");
    return result;
}
std::vector<std::string> UwbDriverRegistry::Drivers() const {
    std::vector<std::string> out;
    for (const auto &item : factories_)
        out.push_back(item.first);
    return out;
}
UwbDriverRegistry BuiltinUwbDrivers() {
    UwbDriverRegistry out;
    out.Register("mock", [](const auto &c) { return std::make_unique<MockUwb>(c); });
#ifdef OPENEMBER_UWB_ONE1000
    out.Register("one1000", [](const auto &c) { return std::make_unique<One1000Uwb>(c); });
#endif
    return out;
}
} // namespace openember::sensor
