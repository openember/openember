// Copyright (c) 2026, OpenEmber Team. SPDX-License-Identifier: Apache-2.0
#pragma once
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace openember::device_inventory {
struct Module {
  std::string id, name, endpoint_id, owner, config, device_key;
  bool required = false, installed = false, enabled = true;
  bool allow_waiting = false;
  std::uint64_t startup_ms = 5000, state_stale_ms = 3500,
                sample_stale_ms = 3000;
};
struct Inventory {
  std::string robot_id, model, robot_sn, revision, purpose;
  std::vector<Module> modules;
  std::map<std::string, std::vector<std::string>> features;
  const Module &Find(const std::string &id) const;
};
// A restricted overlay changes instance facts only, never product requirements.
Inventory Load(const std::string &path, const std::string &overlay = {});
struct Observation {
  std::string robot_id, endpoint_id, owner, session, message;
  std::uint64_t session_started_ns = 0, sequence = 0, sample_sequence = 0;
  std::uint64_t sample_age_ms = 0, communication_age_ms = 0;
  bool evidence_known = false, online = false, failed = false;
  bool sample_observed = false, sample_valid = false,
       communication_valid = false;
};
struct Result {
  Module module;
  std::string state, reason, session;
  bool has_arrival = false, has_progress = false, ready = false;
  std::uint64_t arrival_age_ms = 0, progress_age_ms = 0;
};
struct Feature {
  std::string name;
  bool ready = false;
  std::vector<std::string> blocked_by;
};
class Registry {
public:
  explicit Registry(Inventory config, std::uint64_t started_ms);
  bool Update(const Observation &, std::uint64_t now_ms);
  std::vector<Result> Snapshot(std::uint64_t now_ms) const;
  std::vector<Feature> Features(std::uint64_t now_ms) const;
  const Inventory &Config() const { return config_; }

private:
  struct Record {
    Observation value;
    std::uint64_t arrived = 0, progressed = 0, progress_age = 0, began = 0;
    bool seen = false, has_progress = false;
    std::set<std::string> retired;
  };
  Inventory config_;
  std::uint64_t started_;
  std::map<std::string, Record> records_;
};
} // namespace openember::device_inventory
