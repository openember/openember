#include "board.hpp"
#include "openember/access.hpp"
#include "openember/logging/logger.hpp"
#include <chrono>
#include <stdexcept>
namespace openember::board {
namespace {
std::uint64_t Now() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
bool Id(const std::string &s) {
  return !s.empty() && s.size() <= 80 &&
         s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVW"
                             "XYZ0123456789_.@-") == std::string::npos;
}
} // namespace
GpioOwner::GpioOwner(const Config &config) : config_(config) {
  for (auto &s : config.gpio)
    try {
      lpio::GPIOConfig c;
      c.line = s.line;
      c.direction = lpio::GPIODirection::Output;
      c.activeLow = !s.active_high;
      c.initValue = s.default_on ? lpio::GPIOValue::High : lpio::GPIOValue::Low;
      c.consumer = "openember-board:" + s.id;
      auto line = std::make_unique<lpio::GPIO>(s.chip, c);
      line->open();
      lines_[s.id] = std::move(line);
      logging::default_logger().info("BOARD_GPIO_INITIALIZED id=" + s.id +
                                     " on=" + std::to_string(s.default_on));
    } catch (const std::exception &e) {
      errors_[s.id] = e.what();
      logging::default_logger().warn("BOARD_GPIO_UNAVAILABLE id=" + s.id +
                                     " reason=" + e.what());
    }
}
wire::GpioState GpioOwner::Read() {
  wire::GpioState out;
  out.mutable_observation()->set_valid(true);
  out.mutable_observation()->set_sampled_unix_ms(UnixMs());
  for (auto &s : config_.gpio) {
    auto *line = out.add_lines();
    line->set_id(s.id);
    line->set_label(s.label);
    line->set_chip(s.chip);
    line->set_line(s.line);
    line->set_active_high(s.active_high);
    line->set_default_on(s.default_on);
    auto found = lines_.find(s.id);
    line->set_owned(found != lines_.end());
    if (found != lines_.end())
      try {
        line->set_on(found->second->get() == lpio::GPIOValue::High);
        line->set_value_valid(true);
      } catch (const std::exception &e) {
        line->set_error(e.what());
      }
    else
      line->set_error(errors_[s.id]);
  }
  return out;
}
void GpioOwner::Set(const std::string &id, bool on) {
  auto it = lines_.find(id);
  if (it == lines_.end())
    throw std::invalid_argument("GPIO unavailable or owned elsewhere");
  it->second->set(on ? lpio::GPIOValue::High : lpio::GPIOValue::Low);
  if ((it->second->get() == lpio::GPIOValue::High) != on)
    throw std::runtime_error("GPIO readback mismatch");
}
Manager::Manager(Config config, std::string robot, std::string host,
                 std::string instance, std::string token)
    : config_(std::move(config)), gpio_(config_), token_(std::move(token)) {
  auto *h = snapshot_.mutable_header();
  h->set_robot_id(robot);
  h->set_source_node("board_manager");
  h->set_source_instance(instance);
  snapshot_.set_host_id(host);
  snapshot_.set_board_id(config_.board_id);
  snapshot_.set_online(true);
  snapshot_.set_stale_after_ms(20000);
  *snapshot_.mutable_gpio() = gpio_.Read();
  Stamp();
}
void Manager::Stamp() {
  auto *h = snapshot_.mutable_header();
  h->set_sequence(h->sequence() + 1);
  h->set_timestamp_unix_ns(UnixMs() * 1000000);
}
Snapshot Manager::Latest() {
  std::lock_guard<std::mutex> l(mutex_);
  return snapshot_;
}
void Manager::Poll() {
  unsigned mask = 0;
  {
    std::lock_guard<std::mutex> l(mutex_);
    mask = refresh_;
    if (UnixMs() - last_poll_ >= 5000)
      mask = 7;
    refresh_ = 0;
    if (!mask)
      return;
    last_poll_ = UnixMs();
  }
  wire::SerialState serial;
  wire::UsbState usb;
  wire::StorageState storage;
  if (mask & 1)
    SampleSerial(config_, serial);
  if (mask & 2)
    SampleUsb(usb);
  if (mask & 4)
    SampleStorage(storage);
  std::lock_guard<std::mutex> l(mutex_);
  if (mask & 1)
    *snapshot_.mutable_serial() = std::move(serial);
  if (mask & 2)
    *snapshot_.mutable_usb() = std::move(usb);
  if (mask & 4)
    *snapshot_.mutable_storage() = std::move(storage);
  *snapshot_.mutable_gpio() = gpio_.Read();
  Stamp();
}
Reply Manager::Call(const Request &r) {
  Reply reply;
  reply.set_request_id(r.request_id());
  reply.set_state("failed");
  if (r.ByteSizeLong() > 4096 || !access::SameSecret(r.token(), token_)) {
    reply.set_message("Board credential rejected");
    return reply;
  }
  std::lock_guard<std::mutex> l(mutex_);
  reply.set_service_instance(snapshot_.header().source_instance());
  if (r.operation() == "status") {
    reply.set_state("complete");
    *reply.mutable_snapshot() = snapshot_;
    return reply;
  }
  if (r.operation() != "refresh" && r.operation() != "set_gpio") {
    reply.set_message("Unsupported board operation");
    return reply;
  }
  for (auto it = result_times_.begin(); it != result_times_.end();) {
    if (Now() - it->second > 60000000000ULL) {
      results_.erase(it->first);
      it = result_times_.erase(it);
    } else
      ++it;
  }
  if (r.service_instance() != snapshot_.header().source_instance() ||
      r.expires_monotonic_ns() <= Now() ||
      r.expires_monotonic_ns() - Now() > 5000000000ULL || !Id(r.request_id()) ||
      !Id(r.actor())) {
    reply.set_message(
        "Board instance, lifetime or actor invalid; refresh before retrying");
    return reply;
  }
  auto old = results_.find(r.request_id());
  if (old != results_.end()) {
    const auto &previous = old->second.first;
    if (previous.actor() == r.actor() && previous.gpio_id() == r.gpio_id() &&
        previous.on() == r.on() && previous.operation() == r.operation() &&
        previous.section() == r.section())
      return old->second.second;
    reply.set_message("Board request ID conflict");
    return reply;
  }
  if (results_.size() >= 256) {
    reply.set_message(
        "Board operation busy; recent results expire after 60 seconds");
    return reply;
  }
  bool gpio_dispatched = false;
  try {
    if (r.operation() == "refresh") {
      if (r.section() == "gpio")
        *snapshot_.mutable_gpio() = gpio_.Read();
      else if (r.section() == "serial")
        refresh_ |= 1;
      else if (r.section() == "usb")
        refresh_ |= 2;
      else if (r.section() == "storage")
        refresh_ |= 4;
      else
        throw std::invalid_argument("Unknown board section");
      Stamp();
      reply.set_state("complete");
      reply.set_message("Refresh requested");
    } else if (r.operation() == "set_gpio") {
      if (!Id(r.gpio_id()))
        throw std::invalid_argument("Invalid GPIO id");
      gpio_dispatched = true;
      gpio_.Set(r.gpio_id(), r.on());
      *snapshot_.mutable_gpio() = gpio_.Read();
      Stamp();
      reply.set_state("complete");
    } else
      throw std::invalid_argument("Unsupported board operation");
  } catch (const std::exception &e) {
    reply.set_message(e.what());
    if (gpio_dispatched && !dynamic_cast<const std::invalid_argument *>(&e)) {
      reply.set_state("unknown");
      *snapshot_.mutable_gpio() = gpio_.Read();
      Stamp();
    }
  }
  *reply.mutable_snapshot() = snapshot_;
  logging::default_logger().info(
      "BOARD_OPERATION actor=" + r.actor() + " request_id=" + r.request_id() +
      " operation=" + r.operation() + " gpio=" + r.gpio_id() +
      " on=" + std::to_string(r.on()) + " result=" + reply.state() +
      " reason=" + reply.message());
  results_[r.request_id()] = {r, reply};
  result_times_[r.request_id()] = Now();
  return reply;
}
} // namespace openember::board
