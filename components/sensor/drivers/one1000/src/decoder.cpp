#include "openember/sensor/one1000_decoder.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
namespace openember::sensor {
namespace {
constexpr std::size_t max_tlv = 4096, max_frame = max_tlv + 7;
constexpr double pi = 3.14159265358979323846;
std::uint32_t U32(const std::uint8_t *p) {
    return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) | (std::uint32_t(p[2]) << 16) |
           (std::uint32_t(p[3]) << 24);
}
double F32(const std::uint8_t *p) {
    const auto bits = U32(p);
    float value;
    static_assert(sizeof(value) == 4);
    std::memcpy(&value, &bits, 4);
    return value;
}
std::optional<One1000Frame> Decode(const std::uint8_t *p, std::size_t n, std::uint8_t type,
                                   std::uint8_t seq, std::uint64_t received) {
    if ((type == 0xc5 && (n < 22 || (n > 22 && n < 26))) || (type == 0xc8 && n < 34))
        return {};
    const double r = F32(p + 14), a = F32(p + 18);
    if (!std::isfinite(r) || r < 0 || !std::isfinite(a) || a < -180.0001 || a > 180.0001)
        return {};
    One1000Frame f;
    f.device_time_ms = U32(p);
    f.packet_sequence = seq;
    auto &s = f.sample;
    s.tag_id = std::to_string(U32(p + 8));
    s.stream_id = "tag/" + s.tag_id;
    s.receive_time_monotonic_ns = received;
    s.range_m = r;
    s.range_valid = s.azimuth_valid = true;
    s.azimuth_rad = std::clamp(a, -180., 180.) * pi / 180;
    if (s.azimuth_rad >= pi)
        s.azimuth_rad -= 2 * pi;
    if (type == 0xc5) {
        f.sample_index = U32(p + 4);
        f.has_sample_index = true;
        s.position_source = UwbPositionSource::kSpherical;
        if (n >= 26) {
            const double pitch = F32(p + 22);
            if (std::isfinite(pitch) && pitch >= 0 && pitch <= 90) {
                s.elevation_rad = (90 - pitch) * pi / 180;
                s.elevation_valid = true;
            }
        }
        if (n > 26 && (p[26] > 6 || n < std::size_t(27 + p[26])))
            return {};
    } else {
        s.anchor_id = std::to_string(U32(p + 4));
        s.position_source = UwbPositionSource::kDeviceCartesian;
        s.position_m = {F32(p + 22), F32(p + 26), 0};
        if (!std::isfinite(s.position_m.x) || !std::isfinite(s.position_m.y))
            return {};
        f.position_state = p[30] < 128 ? p[30] : int(p[30]) - 256;
        // The vendor example also contains undocumented state=1. Retain it but
        // do not turn an unknown state into a confirmed usable position.
        const bool known = f.position_state == 0 || f.position_state == -1;
        s.position_xy_valid = known;
        s.range_valid = known;
        s.azimuth_valid = known;
    }
    return f;
}
} // namespace
std::uint16_t One1000Decoder::Crc(const std::uint8_t *p, std::size_t n) {
    std::uint16_t crc = 0;
    for (std::size_t i = 0; i < n; ++i) {
        crc ^= std::uint16_t(p[i]) << 8;
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc & 0x8000) ? (crc << 1) ^ 0x1021 : crc << 1;
    }
    return crc;
}
std::vector<One1000Frame> One1000Decoder::Feed(const std::uint8_t *p, std::size_t n,
                                               std::uint64_t received) {
    std::vector<One1000Frame> out;
    counters_.bytes += n;
    while (n) {
        const auto count = std::min(n, max_frame);
        buffer_.insert(buffer_.end(), p, p + count);
        p += count;
        n -= count;
        Drain(received, out);
    }
    return out;
}
void One1000Decoder::Drain(std::uint64_t received, std::vector<One1000Frame> &out) {
    for (;;) {
        const std::uint8_t header[] = {0x55, 0xaa};
        auto start =
            std::search(buffer_.begin(), buffer_.end(), std::begin(header), std::end(header));
        if (start == buffer_.end()) {
            const bool keep = !buffer_.empty() && buffer_.back() == 0x55;
            buffer_.clear();
            if (keep)
                buffer_.push_back(0x55);
            return;
        }
        buffer_.erase(buffer_.begin(), start);
        if (buffer_.size() < 5)
            return;
        const std::size_t len = buffer_[3] | (std::size_t(buffer_[4]) << 8), size = len + 7;
        if (len > max_tlv) {
            ++counters_.length_errors;
            buffer_.erase(buffer_.begin());
            continue;
        }
        if (buffer_.size() < size)
            return;
        const auto crc = (std::uint16_t(buffer_[size - 2]) << 8) | buffer_[size - 1];
        if (Crc(buffer_.data() + 5, len) != crc) {
            ++counters_.crc_errors;
            buffer_.erase(buffer_.begin());
            continue;
        }
        // Validate every TLV boundary before emitting any part of this frame.
        bool valid = true;
        for (std::size_t pos = 5; pos < size - 2;) {
            if (size - 2 - pos < 2 || std::size_t(buffer_[pos + 1]) + 2 > size - 2 - pos) {
                valid = false;
                break;
            }
            pos += 2 + buffer_[pos + 1];
        }
        if (!valid)
            ++counters_.length_errors;
        else {
            ++counters_.frames;
            for (std::size_t pos = 5; pos < size - 2;) {
                const auto type = buffer_[pos], count = buffer_[pos + 1];
                if (type == 0xc5 || type == 0xc8) {
                    auto f = Decode(buffer_.data() + pos + 2, count, type, buffer_[2], received);
                    if (!f)
                        ++counters_.value_errors;
                    else if (out.size() < 128)
                        out.push_back(std::move(*f));
                    else
                        ++counters_.output_drops;
                } else if (type == 0x59) {
                    if (count >= 3)
                        ++counters_.heartbeats;
                    else
                        ++counters_.length_errors;
                }
                pos += count + 2;
            }
        }
        buffer_.erase(buffer_.begin(), buffer_.begin() + size);
    }
}
} // namespace openember::sensor
