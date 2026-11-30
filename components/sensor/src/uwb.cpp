#include "openember/sensor/uwb.hpp"
#include <cmath>
#include <stdexcept>
namespace openember::sensor {
namespace {
constexpr double pi = 3.14159265358979323846;
double Wrap(double value) {
    value = std::remainder(value, 2 * pi);
    return value >= pi ? value - 2 * pi : value;
}
} // namespace
void ValidateUwbConvention(const UwbConvention &c) {
    if ((c.azimuth_sign != 1 && c.azimuth_sign != -1) ||
        (c.elevation_sign != 1 && c.elevation_sign != -1) || !std::isfinite(c.azimuth_offset_deg) ||
        !std::isfinite(c.elevation_offset_deg) || std::abs(c.azimuth_offset_deg) > 360 ||
        std::abs(c.elevation_offset_deg) > 180 || c.revision.size() >= 64)
        throw std::invalid_argument("invalid UWB convention signs/offsets/revision");
}
bool ValidUwbSample(const UwbSample &s) {
    if (s.sensor_id.empty() || s.sensor_id.size() >= 64 || s.frame_id.empty() ||
        s.frame_id.size() >= 64 || s.tag_id.empty() || s.tag_id.size() >= 64 ||
        s.anchor_id.size() >= 64 || s.stream_id.empty() || s.stream_id.size() >= 64 ||
        s.clock_domain.empty() || s.clock_domain.size() >= 128 || !s.receive_time_monotonic_ns ||
        s.configuration_revision.size() >= 64 || s.sample_clock_domain.size() >= 128 ||
        (s.sample_time_monotonic_ns && s.sample_clock_domain.empty()) ||
        (s.position_source != UwbPositionSource::kUnspecified &&
         s.position_source != UwbPositionSource::kSpherical &&
         s.position_source != UwbPositionSource::kDeviceCartesian))
        return false;
    if (s.range_valid && (!std::isfinite(s.range_m) || s.range_m < 0))
        return false;
    if (s.azimuth_valid &&
        (!std::isfinite(s.azimuth_rad) || s.azimuth_rad < -pi || s.azimuth_rad >= pi))
        return false;
    if (s.elevation_valid &&
        (!std::isfinite(s.elevation_rad) || std::abs(s.elevation_rad) > pi / 2))
        return false;
    if (s.position_xy_valid && (!std::isfinite(s.position_m.x) || !std::isfinite(s.position_m.y)))
        return false;
    if (s.position_z_valid && (!s.position_xy_valid || !std::isfinite(s.position_m.z)))
        return false;
    return true;
}
UwbSample ApplyUwbConvention(const UwbSample &input, const UwbConvention &c) {
    ValidateUwbConvention(c);
    UwbSample s = input;
    s.configuration_revision = c.revision;
    if (s.azimuth_valid)
        s.azimuth_rad = Wrap(c.azimuth_sign * s.azimuth_rad + c.azimuth_offset_deg * pi / 180);
    if (s.elevation_valid) {
        s.elevation_rad = c.elevation_sign * s.elevation_rad + c.elevation_offset_deg * pi / 180;
        s.elevation_valid = std::isfinite(s.elevation_rad) && std::abs(s.elevation_rad) <= pi / 2;
    }
    if (s.position_source == UwbPositionSource::kDeviceCartesian) {
        if (s.position_xy_valid) {
            const double angle = c.azimuth_offset_deg * pi / 180, x = s.position_m.x,
                         y = c.azimuth_sign * s.position_m.y;
            s.position_m.x = std::cos(angle) * x - std::sin(angle) * y;
            s.position_m.y = std::sin(angle) * x + std::cos(angle) * y;
        }
        // A nonzero elevation offset needs full 3D geometry, unavailable in XY.
        if (s.position_z_valid && c.elevation_offset_deg == 0)
            s.position_m.z *= c.elevation_sign;
        else
            s.position_z_valid = false;
    } else {
        s.position_xy_valid = s.position_z_valid = false;
        if (s.range_valid && s.azimuth_valid && s.elevation_valid) {
            const double h = s.range_m * std::cos(s.elevation_rad);
            s.position_m = {h * std::cos(s.azimuth_rad), h * std::sin(s.azimuth_rad),
                            s.range_m * std::sin(s.elevation_rad)};
            s.position_xy_valid = s.position_z_valid = true;
            s.position_source = UwbPositionSource::kSpherical;
        }
    }
    return s;
}
} // namespace openember::sensor
