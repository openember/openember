#include "board.hpp"
#include "openember/config/yaml.hpp"
#include <set>
namespace openember::board {
Config LoadConfig(const std::string &path) {
  auto root = config::LoadYamlFile(path);
  root.CheckKeys({"schema_version", "board_id", "gpio", "serial"});
  root.At("schema_version")
      .Require(root.Get<unsigned>("schema_version") == 1,
               "expected board schema 1");
  Config out;
  out.board_id = root.Get<std::string>("board_id");
  auto safe = [](const std::string &s) {
    return !s.empty() && s.size() <= 80 &&
           s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTU"
                               "VWXYZ0123456789_.-") == std::string::npos;
  };
  root.Require(safe(out.board_id), "invalid board id");
  std::set<std::string> ids, physical;
  if (auto list = root.Find("gpio")) {
    list->Require(list->Type() == config::Kind::kSequence && list->Size() <= 64,
                  "at most 64 GPIO lines");
    for (size_t i = 0; i < list->Size(); ++i) {
      auto n = list->At(i);
      n.CheckKeys({"id", "label", "chip", "line", "active_high", "default_on"});
      GpioSpec s;
      s.id = n.Get<std::string>("id");
      s.label = n.Get<std::string>("label");
      s.chip = n.Get<std::string>("chip");
      s.line = n.At("line").AsInRange<unsigned>(0, 1023);
      s.active_high = n.GetOr<bool>("active_high", true);
      s.default_on = n.Get<bool>("default_on");
      n.Require(
          safe(s.id) && s.label.size() <= 128 &&
              s.chip.rfind("/dev/gpiochip", 0) == 0 && s.chip.size() > 13 &&
              s.chip.substr(13).find_first_not_of("0123456789") ==
                  std::string::npos &&
              ids.insert(s.id).second &&
              physical.insert(s.chip + ":" + std::to_string(s.line)).second,
          "invalid or duplicate GPIO");
      out.gpio.push_back(s);
    }
  }
  if (auto list = root.Find("serial")) {
    list->Require(list->Type() == config::Kind::kSequence && list->Size() <= 64,
                  "at most 64 serial ports");
    for (size_t i = 0; i < list->Size(); ++i) {
      auto n = list->At(i);
      n.CheckKeys({"id", "label", "device"});
      SerialSpec s{n.Get<std::string>("id"), n.Get<std::string>("label"),
                   n.Get<std::string>("device")};
      n.Require(safe(s.id) && ids.insert(s.id).second &&
                    s.label.size() <= 128 && s.device.rfind("/dev/", 0) == 0 &&
                    s.device.size() <= 255 &&
                    s.device.find("..") == std::string::npos &&
                    s.device.find('\0') == std::string::npos,
                "invalid serial port");
      out.serial.push_back(s);
    }
  }
  return out;
}
} // namespace openember::board
