#pragma once
#include "lpio/GPIO.hpp"
#include "openember/msgs/board/v1/board.pb.h"
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
namespace openember::board {
namespace wire = openember::msgs::board::v1;
using Snapshot = wire::BoardStateSnapshot;
using Request = wire::BoardRequest;
using Reply = wire::BoardReply;
struct GpioSpec {
  std::string id, label, chip;
  unsigned line = 0;
  bool active_high = true, default_on = true;
};
struct SerialSpec {
  std::string id, label, device;
};
struct Config {
  std::string board_id;
  std::vector<GpioSpec> gpio;
  std::vector<SerialSpec> serial;
};
Config LoadConfig(const std::string &path);
struct Roots {
  std::string proc = "/proc", sys = "/sys";
};
void SampleSerial(const Config &, wire::SerialState &, const Roots & = {});
void SampleUsb(wire::UsbState &, const Roots & = {});
void SampleStorage(wire::StorageState &);
std::uint64_t UnixMs();
// The sole lifetime owner. HTTP/RPC queries never request or release a line.
class GpioOwner {
public:
  explicit GpioOwner(const Config &);
  wire::GpioState Read();
  void Set(const std::string &id, bool on);

private:
  Config config_;
  std::map<std::string, std::unique_ptr<lpio::GPIO>> lines_;
  std::map<std::string, std::string> errors_;
};
class Manager {
public:
  Manager(Config, std::string robot, std::string host, std::string instance,
          std::string token);
  Reply Call(const Request &);
  Snapshot Latest();
  void Poll();

private:
  void Stamp();
  Config config_;
  GpioOwner gpio_;
  std::mutex mutex_;
  Snapshot snapshot_;
  std::string token_;
  unsigned refresh_ = 7;
  std::uint64_t last_poll_ = 0;
  // Same ID replays return the previous result; changed payloads are rejected.
  std::map<std::string, std::pair<Request, Reply>> results_;
  std::map<std::string, std::uint64_t> result_times_;
};
} // namespace openember::board
