#pragma once
#include "openember/sensor/sensor.hpp"
#include "openember/sensor/types.hpp"
#include <chrono>
#include <cstdint>
#include <string>

namespace openember::sensor {
enum class UwbPositionSource { kUnspecified, kSpherical, kDeviceCartesian };
struct UwbSample {
    std::string sensor_id, frame_id, stream_id, anchor_id, tag_id, clock_domain;
    std::uint64_t sequence = 0, receive_time_monotonic_ns = 0;
    // No device send clock is silently promoted to an acquisition clock.
    std::uint64_t sample_time_monotonic_ns = 0, sample_time_unix_ns = 0;
    std::string sample_clock_domain, configuration_revision;
    double range_m = 0, azimuth_rad = 0, elevation_rad = 0;
    bool range_valid = false, azimuth_valid = false, elevation_valid = false;
    Vector3 position_m;
    bool position_xy_valid = false, position_z_valid = false;
    UwbPositionSource position_source = UwbPositionSource::kUnspecified;
};
struct UwbCapabilities {
    bool range = true, azimuth = true, elevation = false, native_xy = false;
    // Future operations must be implemented by separate optional interfaces and
    // serialized by the same device owner; no settings/upgrade API exists yet.
    bool configuration = false, firmware_update = false;
};
class IUwb : public ISensor {
  public:
    ~IUwb() override = default;
    virtual UwbCapabilities Capabilities() const = 0;
    // One reader; Stop must cancel a pending read. Lifecycle calls are serialized.
    virtual hardware::Result<UwbSample> ReadSample(std::chrono::milliseconds timeout) = 0;
};
// Applied once to driver-normalized SI samples. Does not apply mounting or
// replace device XY using range/angles. Elevation is not Euler pitch.
struct UwbConvention {
    int azimuth_sign = 1, elevation_sign = 1;
    double azimuth_offset_deg = 0, elevation_offset_deg = 0;
    std::string revision;
};
void ValidateUwbConvention(const UwbConvention &config);
UwbSample ApplyUwbConvention(const UwbSample &sample, const UwbConvention &config);
bool ValidUwbSample(const UwbSample &sample);
} // namespace openember::sensor
