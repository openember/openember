// Copyright (c) 2026, OpenEmber Team. SPDX-License-Identifier: Apache-2.0
#include "openember/device_inventory/inventory.hpp"
#include <cstdlib>
#include <filesystem>
#include <regex>
#include <stdexcept>
#include <yaml-cpp/yaml.h>

namespace openember::device_inventory {
namespace {
void Require(bool ok, const std::string &why) {
  if (!ok)
    throw std::invalid_argument("inventory: " + why);
}
void Keys(const YAML::Node &n, std::initializer_list<const char *> allowed) {
  Require(n.IsMap(), "expected mapping");
  std::set<std::string> seen, keys;
  for (auto k : allowed)
    keys.insert(k);
  for (auto item : n) {
    auto k = item.first.as<std::string>();
    Require(seen.insert(k).second && keys.count(k),
            "duplicate/unknown field: " + k);
  }
}
std::string Text(const YAML::Node &n, const char *k,
                 std::string fallback = {}) {
  auto value = n[k] ? n[k].as<std::string>() : fallback;
  Require(value.size() <= 512 && value.find('\0') == std::string::npos,
          "invalid text: " + std::string(k));
  return value;
}
bool Flag(const YAML::Node &n, const char *k, bool fallback) {
  if (!n[k])
    return fallback;
  const auto v = n[k].Scalar();
  Require(v == "true" || v == "false", "boolean required: " + std::string(k));
  return v == "true";
}
std::uint64_t Duration(const YAML::Node &n, const char *key,
                       std::uint64_t fallback) {
  if (!n[key])
    return fallback;
  const auto v = n[key].as<std::uint64_t>();
  Require(v >= 100 && v <= 60000, "duration outside 100..60000 ms");
  return v;
}
std::string Path(const std::string &value, const std::filesystem::path &base) {
  std::string path = value;
  std::size_t pos = 0;
  while ((pos = path.find("${env:", pos)) != std::string::npos) {
    auto end = path.find('}', pos);
    Require(end != std::string::npos, "unfinished environment reference");
    auto name = path.substr(pos + 6, end - pos - 6);
    const char *v = std::getenv(name.c_str());
    Require(!name.empty() && v && *v, "missing environment: " + name);
    path.replace(pos, end - pos + 1, v);
    pos += std::string(v).size();
  }
  Require(path.find("${") == std::string::npos,
          "unsupported path substitution");
  return std::filesystem::absolute(base / path).lexically_normal().string();
}
bool Id(const std::string &v) {
  return v.size() <= 128 &&
         std::regex_match(v, std::regex("[A-Za-z0-9][A-Za-z0-9_.-]*"));
}
} // namespace
const Module &Inventory::Find(const std::string &id) const {
  for (const auto &m : modules)
    if (m.id == id)
      return m;
  throw std::invalid_argument("inventory: unknown module: " + id);
}
Inventory Load(const std::string &path, const std::string &overlay) {
  const auto root = YAML::LoadFile(path);
  Inventory out;
  Keys(root, {"schema_version", "robot_id", "model", "robot_sn",
              "config_revision", "purpose", "modules", "features"});
  Require(root["schema_version"].as<int>() == 1, "unsupported schema_version");
  out.robot_id = Text(root, "robot_id");
  out.model = Text(root, "model");
  out.robot_sn = Text(root, "robot_sn");
  out.revision = Text(root, "config_revision");
  out.purpose = Text(root, "purpose");
  Require(Id(out.robot_id) && Id(out.model) && !out.purpose.empty(),
          "robot_id/model/purpose required");
  auto modules = root["modules"];
  Require(modules.IsMap() && modules.size() <= 64 && modules.size() > 0,
          "modules must contain 1..64 items");
  const auto base = std::filesystem::absolute(path).parent_path();
  std::set<std::string> ids, endpoints;
  for (auto item : modules) {
    Module m;
    m.id = item.first.as<std::string>();
    auto n = item.second;
    Keys(n, {"name", "endpoint_id", "owner", "config", "device_key", "required",
             "installed", "enabled", "check"});
    m.name = Text(n, "name", m.id);
    m.endpoint_id = Text(n, "endpoint_id");
    m.owner = Text(n, "owner");
    Require(Id(m.id) && Id(m.endpoint_id) && Id(m.owner) &&
                ids.insert(m.id).second &&
                endpoints.insert(m.endpoint_id).second,
            "invalid/duplicate module, endpoint or owner");
    Require(n["required"] && n["installed"],
            "required and installed must be explicit");
    m.required = Flag(n, "required", false);
    m.installed = Flag(n, "installed", false);
    m.enabled = Flag(n, "enabled", true);
    m.device_key = Text(n, "device_key");
    auto raw = Text(n, "config");
    Require(!raw.empty(), "owner config required");
    // Resolve paths only after the overlay, so absent modules need no installed
    // files/env.
    m.config = raw;
    if (auto c = n["check"]) {
      Keys(c, {"startup_timeout_ms", "state_stale_ms", "sample_stale_ms",
               "allow_waiting"});
      m.startup_ms = Duration(c, "startup_timeout_ms", m.startup_ms);
      m.state_stale_ms = Duration(c, "state_stale_ms", m.state_stale_ms);
      m.sample_stale_ms = Duration(c, "sample_stale_ms", m.sample_stale_ms);
      m.allow_waiting = Flag(c, "allow_waiting", false);
    }
    out.modules.push_back(std::move(m));
  }
  if (!overlay.empty()) {
    auto o = YAML::LoadFile(overlay);
    Keys(o, {"schema_version", "robot_id", "model", "robot_sn",
             "config_revision", "modules"});
    Require(o["schema_version"].as<int>() == 1 &&
                Text(o, "robot_id") == out.robot_id &&
                Text(o, "model") == out.model,
            "overlay identity mismatch");
    out.robot_sn = Text(o, "robot_sn", out.robot_sn);
    out.revision = Text(o, "config_revision", out.revision);
    auto changes = o["modules"];
    Require(changes.IsMap(), "overlay modules mapping required");
    std::set<std::string> changed;
    for (auto item : changes) {
      auto id = item.first.as<std::string>();
      out.Find(id);
      Require(changed.insert(id).second, "duplicate override module");
      Keys(item.second, {"installed", "enabled"});
      for (auto &m : out.modules)
        if (m.id == id) {
          m.installed = Flag(item.second, "installed", m.installed);
          m.enabled = Flag(item.second, "enabled", m.enabled);
        }
    }
  }
  std::set<std::string> serial_resources;
  for (auto &m : out.modules) {
    if (!m.installed || !m.enabled)
      continue;
    m.config = Path(m.config, base);
    Require(std::filesystem::is_regular_file(m.config),
            "missing config: " + m.config);
    if (!m.device_key.empty()) {
      auto source = YAML::LoadFile(m.config);
      Require(Text(source, "robot_id") == out.robot_id,
              "owner config robot mismatch");
      auto devices = source["devices"];
      Require(devices.IsMap(), "owner devices mapping missing");
      std::set<std::string> found;
      for (auto entry : devices)
        Require(found.insert(entry.first.as<std::string>()).second,
                "duplicate owner device key");
      auto entry = devices[m.device_key];
      Require(entry.IsMap() && Flag(entry, "enabled", true),
              "selected owner device is absent/disabled: " + m.id);
      Require(m.device_key == m.endpoint_id, "device key/endpoint mismatch");
      if (entry["connection"] && entry["connection"]["device"]) {
        auto device = Text(entry["connection"], "device");
        Require(!device.empty() && device.front() == '/',
                "absolute device path required");
        auto canonical = std::filesystem::weakly_canonical(device).string();
        Require(serial_resources.insert(canonical).second,
                "duplicate serial resource: " + device);
      }
    }
  }
  if (auto features = root["features"]) {
    Require(features.IsMap() && features.size() <= 64,
            "features mapping limited to 64");
    for (auto item : features) {
      const auto name = item.first.as<std::string>();
      Require(Id(name) && !out.features.count(name),
              "invalid/duplicate feature");
      auto list = item.second;
      Require(list.IsSequence() && list.size() > 0 && list.size() <= 64,
              "feature dependencies required");
      std::set<std::string> seen;
      for (auto id : list) {
        auto s = id.as<std::string>();
        out.Find(s);
        Require(seen.insert(s).second, "duplicate feature dependency");
        out.features[name].push_back(s);
      }
    }
  }
  return out;
}
} // namespace openember::device_inventory
