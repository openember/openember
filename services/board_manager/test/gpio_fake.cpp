// Test-only GPIO uAPI adapter. Never linked into board_manager or release
// targets.
#include <cerrno>
#include <cstdarg>
#include <cstring>
#include <fcntl.h>
#include <linux/gpio.h>
#include <map>
#include <sys/eventfd.h>
#include <unistd.h>
int gpio_requests = 0, gpio_writes = 0;
std::map<int, int> gpio_values;
extern "C" int __real_open(const char *, int, ...);
extern "C" int __real_ioctl(int, unsigned long, ...);
extern "C" int __wrap_open(const char *path, int flags, ...) {
  if (std::strcmp(path, "/dev/gpiochip999") == 0)
    return eventfd(0, EFD_CLOEXEC);
  if (flags & O_CREAT) {
    va_list a;
    va_start(a, flags);
    auto mode = va_arg(a, int);
    va_end(a);
    return __real_open(path, flags, mode);
  }
  return __real_open(path, flags);
}
extern "C" int __wrap_ioctl(int fd, unsigned long request, ...) {
  va_list a;
  va_start(a, request);
  void *p = va_arg(a, void *);
  va_end(a);
  if (request == GPIO_GET_LINEHANDLE_IOCTL) {
    auto *r = static_cast<gpiohandle_request *>(p);
    r->fd = eventfd(0, EFD_CLOEXEC);
    gpio_values[r->fd] = r->default_values[0];
    ++gpio_requests;
    return 0;
  }
  auto it = gpio_values.find(fd);
  if (it != gpio_values.end()) {
    auto *data = static_cast<gpiohandle_data *>(p);
    if (request == GPIOHANDLE_GET_LINE_VALUES_IOCTL) {
      data->values[0] = it->second;
      return 0;
    }
    if (request == GPIOHANDLE_SET_LINE_VALUES_IOCTL) {
      it->second = data->values[0];
      ++gpio_writes;
      return 0;
    }
  }
  return __real_ioctl(fd, request, p);
}
