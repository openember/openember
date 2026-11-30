#include "serial_settings.hpp"
#include <asm/termbits.h>
#include <sys/ioctl.h>
namespace openember::sensor::uwb_detail {
bool SerialSettings::Save(int fd) noexcept {
    static_assert(sizeof(termios2) <= 64);
    return ioctl(fd, TCGETS2, native.data()) == 0;
}
bool SerialSettings::Restore(int fd) const noexcept {
    return ioctl(fd, TCSETS2, native.data()) == 0;
}
} // namespace openember::sensor::uwb_detail
