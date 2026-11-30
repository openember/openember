#pragma once
#include "openember/sensor/uwb.hpp"
#include <cstddef>
#include <cstdint>
#include <vector>
namespace openember::sensor {
struct One1000Frame {
    UwbSample sample;
    std::uint32_t device_time_ms = 0, sample_index = 0;
    std::uint8_t packet_sequence = 0;
    bool has_sample_index = false;
    int position_state = 0;
};
struct One1000Counters {
    std::uint64_t bytes = 0, frames = 0, crc_errors = 0, length_errors = 0, value_errors = 0,
                  heartbeats = 0;
    std::uint64_t output_drops = 0;
};
// Native C++ decoder based on vendor V3.3 and cross-checked against GeekUWB.
// Buffer <= 2*4103 bytes, returned batch <=128 observations. No device writes.
class One1000Decoder {
  public:
    std::vector<One1000Frame> Feed(const std::uint8_t *data, std::size_t size,
                                   std::uint64_t receive_time_ns);
    void ResetPartial() { buffer_.clear(); }
    const One1000Counters &Counters() const { return counters_; }
    static std::uint16_t Crc(const std::uint8_t *data, std::size_t size);

  private:
    void Drain(std::uint64_t receive_time_ns, std::vector<One1000Frame> &out);
    std::vector<std::uint8_t> buffer_;
    One1000Counters counters_;
};
} // namespace openember::sensor
