#include "openember/hardware/timestamp.hpp"
#include "openember/sensor/diagnostics.hpp"
#include "openember/services/hardware_interface/uwb_endpoint_factory.hpp"
#include <atomic>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>
namespace openember::services::hardware_interface {
namespace {
class UwbEndpoint final : public HardwareEndpoint {
  public:
    UwbEndpoint(EndpointConfig c, EndpointContext context, std::unique_ptr<sensor::IUwb> driver)
        : config_(std::move(c)), context_(std::move(context)), driver_(std::move(driver)) {
        if (!driver_)
            throw std::invalid_argument("UWB driver must not be null");
        status_.endpoint_id = status_.device_id = config_.endpoint_id;
        status_.driver = config_.driver;
        status_.mode = config_.mode;
        status_.observation_status_known = true;
    }
    ~UwbEndpoint() override { Stop(); }
    const std::string &Id() const override { return config_.endpoint_id; }
    bool Configure() override {
        try {
            sensor::ValidateUwbConvention(config_.uwb_convention);
            if (config_.topic.empty() || !config_.command_topic.empty() ||
                driver_->Info().sensor_id != config_.endpoint_id ||
                driver_->Info().frame_id != config_.frame_id)
                throw std::invalid_argument(
                    "UWB endpoint needs a sample-only topic and matching sensor/frame identity");
            std::lock_guard<std::mutex> lock(mutex_);
            status_.state = EndpointState::kConfigured;
            status_.message = "configured";
            return true;
        } catch (const std::exception &e) {
            Error(e.what());
            return false;
        }
    }
    bool Start() override {
        if (running_)
            return true;
        if (thread_.joinable())
            return false;
        try {
            if (!context_.node)
                throw std::runtime_error("UWB requires a node");
            const auto started = driver_->Start();
            if (!started.Ok())
                throw std::runtime_error(started.Err().message);
            publisher_ = context_.node->Advertise<openember::msgs::sensor::v1::UwbObservation>(
                config_.topic);
            progress_.clear();
            {
                std::lock_guard<std::mutex> lock(mutex_);
                status_.state = EndpointState::kRunning;
                status_.degraded = true;
                status_.message = "awaiting UWB data";
            }
            running_ = true;
            thread_ = std::thread(&UwbEndpoint::Run, this);
            return true;
        } catch (const std::exception &e) {
            running_ = false;
            driver_->Stop();
            Error(e.what());
            return false;
        }
    }
    void Stop() noexcept override {
        running_ = false;
        driver_->Stop();
        if (thread_.joinable())
            thread_.join();
        std::lock_guard<std::mutex> lock(mutex_);
        if (status_.state != EndpointState::kError) {
            status_.state = EndpointState::kStopped;
            status_.message = "stopped";
        }
    }
    EndpointStatus Status() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return status_;
    }

  private:
    void Error(const std::string &message, bool timeout = false, bool terminal = true) {
        std::lock_guard<std::mutex> lock(mutex_);
        ++status_.error_count;
        if (timeout)
            ++status_.timeout_count;
        if (terminal)
            status_.state = EndpointState::kError;
        status_.degraded = true;
        status_.message = status_.last_error = message;
    }
    void Run() {
        try {
            while (running_ && openember::Ok()) {
                auto result = driver_->ReadSample(std::chrono::milliseconds(100));
                // Valid protocol frames (including status notifications) prove
                // communication only; they never prove target measurement validity.
                auto* diagnostics = dynamic_cast<sensor::ISensorDiagnostics*>(driver_.get());
                if (diagnostics) for (const auto& counter : diagnostics->ReadDiagnostics()) {
                    if (counter.name == "frames" && counter.value > communication_frames_) {
                        communication_frames_ = counter.value;
                        std::lock_guard<std::mutex> lock(mutex_);
                        status_.last_communication_monotonic_ns = hardware::SteadyTimeNs();
                    }
                }
                if (!running_)
                    break;
                if (!result.Ok()) {
                    const bool timeout = result.Err().code == hardware::ErrorCode::kTimeout;
                    Error(result.Err().message, timeout, !timeout);
                    if (!timeout)
                        break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    continue;
                }
                auto sample = sensor::ApplyUwbConvention(result.Value(), config_.uwb_convention);
                if (!sensor::ValidUwbSample(sample) || sample.sensor_id != config_.endpoint_id ||
                    sample.frame_id != config_.frame_id) {
                    Error("invalid UWB sample metadata or values", false, false);
                    continue;
                }
                const auto it = progress_.find(sample.stream_id);
                if (it != progress_.end() && it->second.first == sample.clock_domain &&
                    sample.sequence <= it->second.second) {
                    Error("repeated/backward UWB observation", false, false);
                    continue;
                }
                if (it == progress_.end() && progress_.size() >= 64) {
                    Error("UWB stream capacity exceeded", false, false);
                    continue;
                }
                progress_[sample.stream_id] = {sample.clock_domain, sample.sequence};
                MessageHeaderContext header{context_.source_node, context_.source_instance,
                                            context_.robot_id, hardware::UnixTimeNs()};
                if (!publisher_.Publish(ToProto(sample, header))) {
                    Error("failed to publish UWB", false, false);
                    continue;
                }
                const auto driver_status = driver_->Status();
                std::lock_guard<std::mutex> lock(mutex_);
                status_.degraded = driver_status.health != hardware::HealthState::kOk;
                status_.message = driver_status.message;
                status_.sequence = sample.sequence;
                ++status_.sample_count;
                ++status_.publish_count;
                status_.last_sample_monotonic_ns = sample.receive_time_monotonic_ns;
                status_.last_publish_monotonic_ns = hardware::SteadyTimeNs();
                status_.sample_valid = sample.range_valid || sample.position_xy_valid;
                status_.last_communication_monotonic_ns = hardware::SteadyTimeNs();
            }
        } catch (const std::exception &e) {
            Error(e.what());
        } catch (...) {
            Error("unexpected UWB worker exception");
        }
        running_ = false;
    }
    EndpointConfig config_;
    EndpointContext context_;
    std::unique_ptr<sensor::IUwb> driver_;
    openember::Publisher<openember::msgs::sensor::v1::UwbObservation> publisher_;
    std::atomic_bool running_{false};
    std::thread thread_;
    mutable std::mutex mutex_;
    EndpointStatus status_;
    std::map<std::string, std::pair<std::string, std::uint64_t>> progress_;
    std::uint64_t communication_frames_ = 0;
};
} // namespace
std::unique_ptr<HardwareEndpoint> MakeUwbEndpoint(EndpointConfig c, EndpointContext context,
                                                  std::unique_ptr<sensor::IUwb> driver) {
    return std::make_unique<UwbEndpoint>(std::move(c), std::move(context), std::move(driver));
}
openember::msgs::sensor::v1::UwbObservation ToProto(const sensor::UwbSample &s,
                                                    const MessageHeaderContext &context) {
    openember::msgs::sensor::v1::UwbObservation out;
    auto *m = out.mutable_metadata();
    auto *h = m->mutable_header();
    h->set_source_node(context.source_node);
    h->set_source_instance(context.source_instance);
    h->set_robot_id(context.robot_id);
    h->set_sequence(s.sequence);
    h->set_timestamp_unix_ns(context.timestamp_unix_ns);
    m->set_sensor_id(s.sensor_id);
    m->set_frame_id(s.frame_id);
    m->set_stream_id(s.stream_id);
    m->set_sequence(s.sequence);
    m->set_clock_domain(s.clock_domain);
    m->set_receive_time_monotonic_ns(s.receive_time_monotonic_ns);
    m->set_sample_time_monotonic_ns(s.sample_time_monotonic_ns);
    m->set_sample_clock_domain(s.sample_clock_domain);
    m->set_sample_time_unix_ns(s.sample_time_unix_ns);
    out.set_anchor_id(s.anchor_id);
    out.set_tag_id(s.tag_id);
    out.set_configuration_revision(s.configuration_revision);
    out.set_range_m(s.range_m);
    out.set_azimuth_rad(s.azimuth_rad);
    out.set_elevation_rad(s.elevation_rad);
    out.set_range_valid(s.range_valid);
    out.set_azimuth_valid(s.azimuth_valid);
    out.set_elevation_valid(s.elevation_valid);
    auto *p = out.mutable_position_m();
    p->set_x(s.position_m.x);
    p->set_y(s.position_m.y);
    p->set_z(s.position_m.z);
    out.set_position_xy_valid(s.position_xy_valid);
    out.set_position_z_valid(s.position_z_valid);
    using Source = openember::msgs::sensor::v1::UwbPositionSource;
    out.set_position_source(s.position_source == sensor::UwbPositionSource::kDeviceCartesian
                                ? Source::UWB_POSITION_SOURCE_DEVICE_CARTESIAN
                            : s.position_source == sensor::UwbPositionSource::kSpherical
                                ? Source::UWB_POSITION_SOURCE_SPHERICAL
                                : Source::UWB_POSITION_SOURCE_UNSPECIFIED);
    return out;
}
} // namespace openember::services::hardware_interface
