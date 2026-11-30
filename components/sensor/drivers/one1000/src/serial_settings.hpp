#pragma once
#include <array>
#include <cstddef>
namespace openember::sensor::uwb_detail {
struct SerialSettings {
    alignas(std::max_align_t) std::array<unsigned char, 64> native{};
    bool Save(int fd) noexcept;
    bool Restore(int fd) const noexcept;
};
} // namespace openember::sensor::uwb_detail
