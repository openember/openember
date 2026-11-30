// Copyright (c) 2026, OpenEmber Team. SPDX-License-Identifier: Apache-2.0
#include "openember/device_inventory/inventory.hpp"
#include <algorithm>
#include <limits>
namespace openember::device_inventory {
Registry::Registry(Inventory config, std::uint64_t started_ms)
    : config_(std::move(config)), started_(started_ms) {}
bool Registry::Update(const Observation &o, std::uint64_t now) {
  if (o.robot_id != config_.robot_id || o.session.empty() ||
      o.session.size() > 128 || !o.sequence || !o.session_started_ns ||
      o.message.size() > 1024)
    return false;
  const Module *match = nullptr;
  for (const auto &m : config_.modules)
    if (m.endpoint_id == o.endpoint_id && m.owner == o.owner)
      match = &m;
  if (!match || !match->installed || !match->enabled)
    return false;
  auto &r = records_[match->id];
  const bool new_session = !r.seen || r.value.session != o.session;
  if (r.retired.count(o.session))
    return false;
  if (r.seen) {
    if (r.value.session == o.session) {
      if (o.session_started_ns != r.value.session_started_ns ||
          o.sequence <= r.value.sequence ||
          o.sample_sequence < r.value.sample_sequence)
        return false;
    } else {
      if (r.retired.size() >= 32 ||
          o.session_started_ns <= r.value.session_started_ns)
        return false;
      r.retired.insert(r.value.session);
      r.has_progress = false;
    }
  }
  if (o.evidence_known && o.sample_observed && o.sample_valid &&
      o.sample_sequence &&
      (!r.seen || r.value.session != o.session ||
       o.sample_sequence > r.value.sample_sequence)) {
    r.progressed = now;
    r.progress_age = o.sample_age_ms;
    r.has_progress = true;
  }
  r.value = o;
  if (new_session)
    r.began = now;
  r.arrived = now;
  r.seen = true;
  return true;
}
std::vector<Result> Registry::Snapshot(std::uint64_t now) const {
  std::vector<Result> out;
  for (const auto &m : config_.modules) {
    Result s;
    s.module = m;
    if (!m.installed) {
      s.state = m.required ? "missing" : "not_installed";
      s.reason = m.required ? "required module is not installed"
                            : "optional module is not installed";
    } else if (!m.enabled) {
      s.state = "disabled";
      s.reason = "module is administratively disabled";
    } else {
      auto it = records_.find(m.id);
      if (it == records_.end() || !it->second.seen) {
        s.state = now - started_ < m.startup_ms ? "checking" : "missing";
        s.reason = s.state == "checking" ? "awaiting owner check"
                                         : "owner check deadline exceeded";
      } else {
        const auto &r = it->second;
        const auto &o = r.value;
        s.has_arrival = true;
        s.arrival_age_ms = now - r.arrived;
        s.session = o.session;
        s.has_progress = r.has_progress;
        if (r.has_progress) {
          const auto elapsed = now - r.progressed;
          s.progress_age_ms =
              r.progress_age >
                      std::numeric_limits<std::uint64_t>::max() - elapsed
                  ? std::numeric_limits<std::uint64_t>::max()
                  : elapsed + r.progress_age;
        }
        if (s.arrival_age_ms > m.state_stale_ms) {
          s.state = "stale";
          s.reason = "owner state expired";
        } else if (o.failed || !o.online) {
          s.state = "fault";
          s.reason =
              o.message.empty() ? "owner reports unavailable" : o.message;
        } else if (!o.evidence_known) {
          s.state = "checking";
          s.reason = "owner has no supported observation evidence";
          if (now - r.began >= m.startup_ms)
            s.state = "fault";
        } else if (r.has_progress && o.sample_valid &&
                   s.progress_age_ms <= m.sample_stale_ms &&
                   o.sample_age_ms <= m.sample_stale_ms &&
                   s.arrival_age_ms <= m.sample_stale_ms - o.sample_age_ms) {
          s.state = "available";
          s.reason = "fresh valid observation";
          s.ready = true;
        } else if (m.allow_waiting && o.communication_valid &&
                   o.communication_age_ms <= m.state_stale_ms &&
                   s.arrival_age_ms <=
                       m.state_stale_ms - o.communication_age_ms &&
                   !r.has_progress) {
          s.state = "waiting";
          s.reason = "device communicates; awaiting valid measurement";
        } else if (r.has_progress) {
          s.state = "stale";
          s.reason = "valid measurement is not progressing";
        } else if (now - r.began < m.startup_ms) {
          s.state = "checking";
          s.reason = "awaiting valid observation";
        } else {
          s.state = "fault";
          s.reason = "no fresh valid observation before deadline";
        }
      }
    }
    out.push_back(std::move(s));
  }
  return out;
}
std::vector<Feature> Registry::Features(std::uint64_t now) const {
  auto states = Snapshot(now);
  std::vector<Feature> out;
  for (const auto &[name, deps] : config_.features) {
    Feature f;
    f.name = name;
    f.ready = true;
    for (const auto &id : deps)
      for (const auto &state : states)
        if (state.module.id == id && !state.ready) {
          f.ready = false;
          f.blocked_by.push_back(id);
        }
    out.push_back(std::move(f));
  }
  return out;
}
} // namespace openember::device_inventory
