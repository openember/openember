// Copyright (c) 2026, OpenEmber Team. SPDX-License-Identifier: Apache-2.0
#include "openember/device_inventory/inventory.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <unistd.h>
using namespace openember::device_inventory;
void Check(bool ok, const char *why) {
  if (!ok)
    throw std::runtime_error(why);
}
int main() {
  try {
    Inventory c;
    c.robot_id = "robot";
    c.model = "model";
    Module m;
    m.id = "imu";
    m.endpoint_id = "sensor0";
    m.owner = "imu_hi";
    m.required = m.installed = true;
    m.startup_ms = 1000;
    m.state_stale_ms = 500;
    m.sample_stale_ms = 300;
    c.modules = {m};
    Module u = m;
    u.id = "uwb";
    u.endpoint_id = "uwb0";
    u.owner = "uwb_hi";
    u.required = false;
    u.installed = false;
    u.allow_waiting = true;
    c.modules.push_back(u);
    c.features["motion"] = {"imu"};
    c.features["follow"] = {"imu", "uwb"};
    Registry r(c, 1000);
    Check(r.Snapshot(1100)[0].state == "checking", "startup pending");
    Check(r.Snapshot(2100)[0].state == "missing", "startup deadline exceeded");
    Check(r.Snapshot(1100)[1].state == "not_installed",
          "optional not installed");
    Observation o;
    o.robot_id = "robot";
    o.endpoint_id = "sensor0";
    o.owner = "imu_hi";
    o.session = "one";
    o.sequence = 1;
    o.session_started_ns = 100;
    o.evidence_known = o.online = o.sample_observed = o.sample_valid = true;
    o.sample_sequence = 1;
    o.sample_age_ms = 10;
    Check(r.Update(o, 1100), "first observation");
    Check(r.Snapshot(1100)[0].ready, "fresh sample");
    Check(!r.Update(o, 1200), "duplicate rejected");
    o.sequence = 2;
    Check(r.Update(o, 1400), "new owner state");
    Check(r.Snapshot(1450)[0].state == "stale", "repeated sample expires");
    o.sequence = 3;
    o.sample_sequence = 2;
    o.sample_age_ms = 600;
    Check(r.Update(o, 1500), "old sample evidence retained");
    Check(!r.Snapshot(1500)[0].ready, "old sample not blessed");
    o.sequence = 4;
    o.sample_sequence = 3;
    o.sample_age_ms = 0;
    r.Update(o, 1600);
    Check(r.Features(1600)[1].ready, "motion ready");
    Check(!r.Features(1600)[0].ready, "follow blocked by absent uwb");
    auto old = o;
    o.session = "two";
    o.session_started_ns = 200;
    o.sequence = 1;
    o.sample_sequence = 1;
    r.Update(o, 1700);
    Check(r.Snapshot(1700)[0].ready, "new owner session");
    old.sequence = 100;
    old.sample_sequence = 100;
    Check(!r.Update(old, 1750), "old session rejected");
    o.session = "unknown-old";
    o.session_started_ns = 150;
    Check(!r.Update(o, 1760), "unseen older session rejected");
    o.session = "two";
    o.session_started_ns = 200;
    o.sequence = 2;
    o.sample_sequence = 0;
    Check(!r.Update(o, 1770), "sample regression rejected");
    Check(r.Snapshot(2300)[0].state == "stale", "owner expires");
    o.session = "three";
    o.session_started_ns = 300;
    o.sequence = 1;
    o.sample_sequence = 1;
    o.sample_age_ms = ~std::uint64_t{0};
    Check(r.Update(o, 2400), "extreme age report accepted as stale evidence");
    Check(!r.Snapshot(2402)[0].ready,
          "age overflow must not make sample fresh");

    c.modules[1].installed = true;
    Registry waiting(c, 0);
    Observation w;
    w.robot_id = "robot";
    w.endpoint_id = "uwb0";
    w.owner = "uwb_hi";
    w.session = "uwb-session";
    w.session_started_ns = 100;
    w.sequence = 1;
    w.evidence_known = w.online = w.communication_valid = true;
    Check(waiting.Update(w, 1200), "communication report");
    Check(waiting.Snapshot(1200)[1].state == "waiting", "no tag is waiting");
    Check(!waiting.Snapshot(1200)[1].ready, "waiting never means range ready");
    w.sequence = 2;
    w.sample_valid = w.sample_observed = true;
    w.sample_sequence = 1;
    waiting.Update(w, 1300);
    Check(waiting.Snapshot(1300)[1].ready, "tag available");
    w.sequence = 3;
    w.sample_valid = false;
    waiting.Update(w, 1400);
    Check(!waiting.Snapshot(1400)[1].ready, "invalid sample blocks");
    w.sequence = 4;
    w.failed = true;
    waiting.Update(w, 1500);
    Check(waiting.Snapshot(1500)[1].state == "fault", "device fault");
    const auto prefix = "/tmp/oe-inventory-test-" + std::to_string(getpid());
    const auto file = prefix + ".yaml", overlay = prefix + "-override.yaml";
    const std::string text =
        "schema_version: 1\nrobot_id: robot\nmodel: model\npurpose: "
        "bench\nmodules:\n  uwb:\n    name: UWB\n    endpoint_id: uwb0\n    "
        "owner: uwb_hi\n    config: ${env:OE_UNUSED_ABSENT_DEVICE}\n    "
        "required: false\n    installed: false\nfeatures:\n  follow: [uwb]\n";
    {
      std::ofstream f(file);
      f << text;
    }
    auto loaded = Load(file);
    Check(!loaded.modules[0].installed, "absent env not required");
    {
      std::ofstream f(overlay);
      f << "schema_version: 1\nrobot_id: wrong\nmodules: {}\n";
    }
    bool rejected = false;
    try {
      Load(file, overlay);
    } catch (...) {
      rejected = true;
    }
    Check(rejected, "invalid overlay identity rejected");
    {
      std::ofstream f(file);
      f << text << "unknown_field: 1\n";
    }
    rejected = false;
    try {
      Load(file);
    } catch (...) {
      rejected = true;
    }
    Check(rejected, "unknown fields rejected");
    unlink(file.c_str());
    unlink(overlay.c_str());
    std::cout << "inventory: freshness, sessions, features and config "
                 "validation passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
