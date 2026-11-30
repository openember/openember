#include "openember/sensor/one1000_uwb.hpp"
#include "lpio/SerialPort.hpp"
#include "openember/hardware/timestamp.hpp"
#include "openember/sensor/one1000_decoder.hpp"
#include "serial_settings.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <poll.h>
#include <random>
#include <stdexcept>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
namespace openember::sensor {
namespace hw = hardware;
namespace {
using Clock = std::chrono::steady_clock;
void Check(bool ok, const char *what) {
    if (!ok)
        throw std::runtime_error(std::string(what) + ": " + std::strerror(errno));
}
bool Advances(std::uint32_t now, std::uint32_t old) {
    const auto d = std::uint32_t(now - old);
    return d && d < 0x80000000u;
}
} // namespace
struct One1000Uwb::Impl {
    explicit Impl(UwbDriverConfig c) : config(std::move(c)) {
        info.sensor_id = config.sensor_id;
        info.frame_id = config.frame_id;
        info.model = config.model;
        info.name = "ONE1000 UWB anchor";
        info.vendor = "全迹";
        info.driver = "one1000";
        info.type = SensorType::kUwb;
        info.bus_type = SensorBusType::kSerial;
        info.fetch_mode = SensorFetchMode::kEvent;
    }
    void Cleanup() noexcept {
        serial.reset();
        pending.clear();
        progress.clear();
        decoder.ResetPartial();
        if (guard >= 0) {
            if (saved)
                restored = original.Restore(guard);
            if (exclusive)
                ioctl(guard, TIOCNXCL);
            close(guard);
            guard = -1;
        }
        saved = exclusive = false;
    }
    void Error(hw::ErrorCode code, const std::string &text) {
        status.last_error = hw::MakeError(code, text);
        status.message = text;
        ++status.error_count;
        status.availability = code == hw::ErrorCode::kTimeout ? hw::DeviceAvailability::kDegraded
                                                              : hw::DeviceAvailability::kError;
        status.health =
            code == hw::ErrorCode::kTimeout ? hw::HealthState::kStale : hw::HealthState::kError;
    }
    UwbDriverConfig config;
    SensorInfo info;
    mutable std::mutex mutex;
    std::atomic_bool stopped{true};
    std::unique_ptr<lpio::SerialPort> serial;
    int guard = -1;
    bool saved = false, exclusive = false, restored = false;
    uwb_detail::SerialSettings original;
    One1000Decoder decoder;
    std::deque<One1000Frame> pending;
    struct Progress {
        std::uint32_t time, index;
    };
    std::map<std::string, Progress> progress;
    std::uint64_t accepted = 0, rejected = 0, timeouts = 0, queue_drops = 0,
                  partial_expirations = 0;
    std::string domain;
    hw::DeviceStatus status;
    Clock::time_point last_bytes;
};
One1000Uwb::One1000Uwb(UwbDriverConfig config) : impl_(std::make_unique<Impl>(std::move(config))) {}
One1000Uwb::~One1000Uwb() { Stop(); }
const SensorInfo &One1000Uwb::Info() const { return impl_->info; }
UwbCapabilities One1000Uwb::Capabilities() const {
    UwbCapabilities c;
    c.elevation = c.native_xy = true;
    return c;
}
hw::DeviceStatus One1000Uwb::Status() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->status;
}
std::vector<DiagnosticCounter> One1000Uwb::ReadDiagnostics() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const auto &p = *impl_;
    const auto &d = p.decoder.Counters();
    return {{"bytes", d.bytes},
            {"frames", d.frames},
            {"crc_errors", d.crc_errors},
            {"length_errors", d.length_errors},
            {"value_errors", d.value_errors},
            {"heartbeats", d.heartbeats},
            {"accepted", p.accepted},
            {"rejected_progress", p.rejected},
            {"timeouts", p.timeouts},
            {"queue_drops", p.queue_drops + d.output_drops},
            {"partial_expirations", p.partial_expirations},
            {"host_settings_restored", p.restored ? 1u : 0u}};
}
hw::Result<void> One1000Uwb::Start() {
    auto &p = *impl_;
    std::lock_guard<std::mutex> lock(p.mutex);
    if (!p.stopped)
        return hw::Result<void>::Success();
    p.Cleanup();
    p.status = {};
    p.decoder = {};
    p.accepted = p.rejected = p.timeouts = p.queue_drops = p.partial_expirations = 0;
    p.restored = false;
    try {
        const auto &c = p.config;
        if (c.driver != "one1000" || c.protocol != "one1000-v3" ||
            (c.model != "ONE1000" && c.model != "ONE1000-B1") || c.device.empty() ||
            c.device.front() != '/' || c.sensor_id.empty() || c.frame_id.empty() ||
            c.sensor_id.size() >= 64 || c.frame_id.size() >= 64 || c.anchor_id.size() >= 64 ||
            c.rx_poll_wait_ms < 1 || c.rx_poll_wait_ms > 10)
            throw std::invalid_argument(
                "ONE1000 requires explicit model/protocol, absolute serial path and poll 1..10 ms");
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
            throw std::invalid_argument("unsupported ONE1000 host baud rate");
        }
        p.guard = open(c.device.c_str(), O_RDONLY | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
        Check(p.guard >= 0, "open UWB guard");
        Check(flock(p.guard, LOCK_EX | LOCK_NB) == 0, "lock UWB device");
        Check(p.original.Save(p.guard), "save UART settings");
        p.saved = true;
        lpio::SerialPortConfig settings;
        settings.baudRate = c.baud_rate;
        settings.nonBlocking = true;
        p.serial = std::make_unique<lpio::SerialPort>(c.device, settings);
        p.serial->open(lpio::OpenMode::ReadOnly);
        Check(ioctl(p.guard, TIOCEXCL) == 0, "make UWB device exclusive");
        p.exclusive = true;
        Check(tcflush(p.guard, TCIFLUSH) == 0, "flush prior UART input");
        p.domain = "one1000-" + std::to_string(hw::SteadyTimeNs()) + "-" +
                   std::to_string(std::random_device{}());
        p.last_bytes = Clock::now();
        p.stopped = false;
        p.status.availability = hw::DeviceAvailability::kDegraded;
        p.status.health = hw::HealthState::kStale;
        p.status.message = "awaiting UWB measurements; tag must already be bound and ranging";
        return hw::Result<void>::Success();
    } catch (const std::exception &e) {
        p.Cleanup();
        p.Error(hw::ErrorCode::kOpenFailed, e.what());
        return hw::Result<void>::Failure(p.status.last_error);
    }
}
void One1000Uwb::Stop() noexcept {
    auto &p = *impl_;
    p.stopped = true;
    std::lock_guard<std::mutex> lock(p.mutex);
    p.Cleanup();
    p.status.availability = hw::DeviceAvailability::kOffline;
    if (p.status.health != hw::HealthState::kError)
        p.status.health = hw::HealthState::kStale;
}
hw::Result<UwbSample> One1000Uwb::ReadSample(std::chrono::milliseconds timeout) {
    using Result = hw::Result<UwbSample>;
    auto &p = *impl_;
    std::lock_guard<std::mutex> lock(p.mutex);
    if (timeout.count() < 0 || timeout > std::chrono::seconds(60))
        return Result::Failure(
            hw::MakeError(hw::ErrorCode::kInvalidConfig, "UWB read timeout must be 0..60000 ms"));
    const auto end = Clock::now() + timeout;
    do {
        if (p.stopped)
            return Result::Failure(hw::MakeError(hw::ErrorCode::kNotRunning, "UWB stopped"));
        while (!p.pending.empty()) {
            auto f = std::move(p.pending.front());
            p.pending.pop_front();
            auto &s = f.sample;
            const auto key = s.stream_id + (f.has_sample_index ? "/c5" : "/c8");
            const auto it = p.progress.find(key);
            if (it != p.progress.end()) {
                const auto &prev = it->second;
                if (!Advances(f.device_time_ms, prev.time) &&
                    !(f.device_time_ms == prev.time && f.has_sample_index &&
                      Advances(f.sample_index, prev.index))) {
                    ++p.rejected;
                    continue;
                }
            } else if (p.progress.size() >= 64) {
                ++p.rejected;
                continue;
            }
            p.progress[key] = {f.device_time_ms, f.sample_index};
            s.sensor_id = p.info.sensor_id;
            s.frame_id = p.info.frame_id;
            s.clock_domain = p.domain;
            if (s.anchor_id.empty())
                s.anchor_id = p.config.anchor_id;
            s.sequence = ++p.accepted;
            p.status.sequence = s.sequence;
            p.status.last_error = {};
            const bool usable = s.range_valid || s.position_xy_valid;
            p.status.availability =
                usable ? hw::DeviceAvailability::kOnline : hw::DeviceAvailability::kDegraded;
            p.status.health = usable ? hw::HealthState::kOk : hw::HealthState::kWarning;
            p.status.message = usable ? "receiving ONE1000 observations"
                                      : "ONE1000 invalid/unknown position state=" +
                                            std::to_string(f.position_state);
            return Result::Success(std::move(s));
        }
        try {
            const auto remaining =
                std::chrono::duration_cast<std::chrono::milliseconds>(end - Clock::now()).count();
            pollfd ready{p.guard, POLLIN, 0};
            const int polled = poll(
                &ready, 1,
                static_cast<int>(std::clamp<std::int64_t>(remaining, 0, p.config.rx_poll_wait_ms)));
            if (polled < 0 && errno == EINTR)
                continue;
            Check(polled >= 0, "poll UWB UART");
            if (ready.revents & (POLLERR | POLLHUP | POLLNVAL))
                throw std::runtime_error("UWB serial disconnected");
            if (ready.revents & POLLIN) {
                std::array<std::byte, 4096> bytes;
                const auto size = p.serial->read(bytes);
                if (size) {
                    p.last_bytes = Clock::now();
                    auto frames =
                        p.decoder.Feed(reinterpret_cast<const std::uint8_t *>(bytes.data()), size,
                                       hw::SteadyTimeNs());
                    for (auto &f : frames) {
                        if (p.pending.size() >= 128) {
                            p.pending.pop_front();
                            ++p.queue_drops;
                        }
                        p.pending.push_back(std::move(f));
                    }
                }
            } else if (Clock::now() - p.last_bytes > std::chrono::milliseconds(500)) {
                p.decoder.ResetPartial();
                p.last_bytes = Clock::now();
                ++p.partial_expirations;
            }
        } catch (const std::exception &e) {
            p.stopped = true;
            p.Cleanup();
            p.Error(hw::ErrorCode::kDisconnected, e.what());
            return Result::Failure(p.status.last_error);
        }
    } while (Clock::now() < end || !p.pending.empty());
    ++p.timeouts;
    p.Error(hw::ErrorCode::kTimeout, "no new UWB measurement before deadline");
    return Result::Failure(p.status.last_error);
}
} // namespace openember::sensor
