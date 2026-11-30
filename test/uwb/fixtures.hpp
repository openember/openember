#pragma once
#include "openember/sensor/one1000_decoder.hpp"
#include <cstdint>
#include <sstream>
#include <vector>
namespace fixtures {
inline std::vector<std::uint8_t> Hex(const char *text) {
    std::istringstream input(text);
    std::vector<std::uint8_t> out;
    unsigned value;
    while (input >> std::hex >> value)
        out.push_back(value);
    return out;
}
// Vendor V3.3 golden vectors (C5/C8/heartbeat); also used by GeekUWB tests.
inline auto C5() {
    return Hex("55 AA 32 28 00 C5 26 95 88 00 00 00 00 00 00 00 00 00 00 00 00 7F D8 D6 3E 34 33 "
               "29 C3 93 C4 6E 42 06 D6 D8 CF D3 D7 D6 FF FF FF FF 62 D1 87");
}
inline auto C8() {
    return Hex("55 AA BA 24 00 C8 22 43 C8 0F 00 C9 01 00 00 00 00 00 00 01 09 4C C5 BD 3E 0E 26 "
               "65 C0 79 66 BD 3E 61 9E BD BC 01 00 CA 62 3A D8");
}
inline void FixCrc(std::vector<std::uint8_t> &bytes) {
    const auto crc = openember::sensor::One1000Decoder::Crc(bytes.data() + 5, bytes.size() - 7);
    bytes[bytes.size() - 2] = crc >> 8;
    bytes.back() = crc & 255;
}
inline void Put32(std::vector<std::uint8_t> &bytes, std::size_t offset, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i)
        bytes[offset + i] = (value >> (8 * i)) & 255;
}
inline auto C5At(std::uint32_t time, std::uint32_t index = 0, std::uint32_t tag = 0) {
    auto bytes = C5();
    Put32(bytes, 7, time);
    Put32(bytes, 11, index);
    Put32(bytes, 15, tag);
    FixCrc(bytes);
    return bytes;
}
} // namespace fixtures
