/* Copyright (c) 2026, OpenEmber Team. SPDX-License-Identifier: Apache-2.0 */
#include <sstream>
#include "openember/logging/scoped.hpp"
#include "openember/device_inventory/inventory.hpp"
#include "openember/init.hpp"
#include "openember/launch.hpp"
#include "openember/link/options.hpp"
#include "openember/msgs/device/v1/device.pb.h"
#include "openember/msgs/diagnostics/v1/diagnostics.pb.h"
#include "openember/msgs/node/v1/node.pb.h"
#include "openember/node.hpp"
#include <chrono>
#include <csignal>
#include <iostream>
#include <map>
#include <mutex>
#include <thread>
#include <unistd.h>
namespace d = openember::msgs::device::v1;
namespace inv = openember::device_inventory;
namespace {
volatile std::sig_atomic_t stopped = 0;
void Stop(int) { stopped = 1; }
std::uint64_t Now() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
std::uint64_t Unix() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}
void Header(openember::msgs::common::v1::Header *h, const std::string &robot,
            const std::string &session, std::uint64_t seq) {
  h->set_robot_id(robot);
  h->set_source_node("device_manager");
  h->set_source_instance(session);
  h->set_sequence(seq);
  h->set_timestamp_unix_ns(Unix());
}
} // namespace
int main(int argc, char **argv) {
  openember::logging::DeinitGuard logging_guard;
  try {
    openember::logging::init_if_needed("device_manager");
    openember::logging::default_logger().info("initializing node");
    std::string config, overlay, connect = "tcp/127.0.0.1:7447",
                                 robot = "openember";
    bool check_config = false;
    for (int i = 1; i < argc; ++i) {
      const std::string arg = argv[i];
      if (arg == "--check-config") {
        check_config = true;
        continue;
      }
      if (arg == "--help") {
        std::cout << "device_manager [--config inventory.yaml] [--override "
                     "instance.yaml] [--robot ID] [--connect LOCATOR]\n";
        return 0;
      }
      if (i + 1 == argc)
        throw std::invalid_argument("missing option value");
      const std::string value = argv[++i];
      if (arg == "--config")
        config = value;
      else if (arg == "--override")
        overlay = value;
      else if (arg == "--robot")
        robot = value;
      else if (arg == "--connect")
        connect = value;
      else
        throw std::invalid_argument("unknown device_manager option: " + arg);
    }
    if (config.empty() && !overlay.empty())
      throw std::invalid_argument("override requires config");
    inv::Inventory inventory;
    inventory.robot_id = robot;
    if (!config.empty())
      inventory = inv::Load(config, overlay);
    if (check_config) {
      if (config.empty())
        throw std::invalid_argument("--check-config requires --config");
      std::cout << "INVENTORY_CONFIG_OK robot=" << inventory.robot_id
                << " modules=" << inventory.modules.size() << '\n';
      return 0;
    }
    robot = inventory.robot_id;
    const auto session =
        "devices-" + std::to_string(Unix()) + "-" + std::to_string(getpid());
    inv::Registry registry(inventory, Now());
    std::mutex mutex;
    std::map<std::string, d::DeviceInfo> infos;
    std::map<std::string, d::DeviceState> states;
    for (const auto &m : inventory.modules) {
      auto &info = infos[m.endpoint_id];
      Header(info.mutable_header(), robot, session, 0);
      info.set_device_id(m.endpoint_id);
      info.set_name(m.name);
      auto *label = info.add_labels();
      label->set_key("module_id");
      label->set_value(m.id);
    }
    openember::RuntimeOptions options;
    options.robot_id = robot;
    options.link = openember::link::LocalClientOptions();
    options.link.connect = connect;
    std::signal(SIGINT, Stop);
    std::signal(SIGTERM, Stop);
    openember::Init(options);
    {
      auto node = openember::CreateNode("device_manager");
      auto info_sub =
          node->Subscribe<d::DeviceInfo>("/devices/*/info", [&](const auto &m) {
            if (m.header().robot_id() != robot || m.device_id().empty() ||
                m.ByteSizeLong() > 16384)
              return;
            std::lock_guard<std::mutex> lock(mutex);
            if (!config.empty()) {
              bool expected = false;
              for (const auto &module : inventory.modules)
                if (module.endpoint_id == m.device_id() &&
                    module.owner == m.header().source_node())
                  expected = true;
              if (!expected)
                return;
            }
            if (!infos.count(m.device_id()) && infos.size() >= 64)
              return;
            infos[m.device_id()] = m;
          });
      auto state_sub = node->Subscribe<d::DeviceState>(
          "/devices/*/state", [&](const auto &m) {
            if (m.ByteSizeLong() > 16384)
              return;
            inv::Observation o;
            const auto &h = m.header();
            o.robot_id = h.robot_id();
            o.endpoint_id = m.device_id();
            o.owner = h.source_node();
            o.session = h.source_instance();
            o.sequence = h.sequence();
            o.session_started_ns = m.owner_start_time_unix_ns();
            o.sample_sequence = m.sample_sequence();
            o.sample_age_ms = m.sample_age_ms();
            o.communication_age_ms = m.communication_age_ms();
            o.communication_valid = m.communication_valid();
            o.evidence_known = m.observation_status_known();
            o.sample_valid = m.sample_valid();
            o.sample_observed = m.sample_observed();
            o.online = m.availability() == d::DEVICE_AVAILABILITY_ONLINE ||
                       m.availability() == d::DEVICE_AVAILABILITY_DEGRADED;
            o.failed =
                m.availability() == d::DEVICE_AVAILABILITY_ERROR ||
                m.health() == openember::msgs::common::v1::HEALTH_STATE_ERROR;
            o.message = m.message();
            std::lock_guard<std::mutex> lock(mutex);
            if (registry.Update(o, Now()))
              states[m.device_id()] = m;
          });
      std::uint64_t sequence = 0;
      auto snapshot = [&] {
        d::DeviceInventorySnapshot s;
        Header(s.mutable_header(), robot, session, ++sequence);
        s.set_manager_session(session);
        s.set_online(true);
        s.set_stale_after_ms(3500);
        s.set_configured(!config.empty());
        s.set_model(inventory.model);
        s.set_robot_sn(inventory.robot_sn);
        s.set_config_revision(inventory.revision);
        s.set_purpose(inventory.purpose);
        bool complete = true, required = true;
        for (const auto &r : registry.Snapshot(Now())) {
          auto *c = s.add_devices();
          c->set_module_id(r.module.id);
          c->set_endpoint_id(r.module.endpoint_id);
          c->set_name(r.module.name);
          c->set_owner(r.module.owner);
          c->set_required(r.module.required);
          c->set_installed(r.module.installed);
          c->set_enabled(r.module.enabled);
          c->set_state(r.state);
          c->set_reason(r.reason);
          c->set_observation_ready(r.ready);
          c->set_arrival_observed(r.has_arrival);
          c->set_arrival_age_ms(r.arrival_age_ms);
          c->set_progress_observed(r.has_progress);
          c->set_progress_age_ms(r.progress_age_ms);
          c->set_owner_session(r.session);
          complete = complete && r.state != "checking";
          if (r.module.required && !r.ready)
            required = false;
        }
        for (const auto &f : registry.Features(Now())) {
          auto *out = s.add_features();
          out->set_name(f.name);
          out->set_observation_ready(f.ready);
          for (const auto &id : f.blocked_by)
            out->add_blocked_by(id);
        }
        s.set_initial_check_complete(complete);
        s.set_required_devices_ready(!config.empty() && required);
        return s;
      };
      auto publisher =
          node->Advertise<d::DeviceInventorySnapshot>("/devices/inventory");
      auto diagnostics =
          node->Advertise<openember::msgs::diagnostics::v1::DiagnosticArray>(
              "/diagnostics/device_manager");
      auto query = node->CreateService<d::DeviceQuery, d::DeviceQueryResponse>(
          "/devices/query", [&](const auto &req) {
            std::lock_guard<std::mutex> lock(mutex);
            d::DeviceQueryResponse response;
            Header(response.mutable_header(), robot, session, sequence);
            response.mutable_status()->set_message("ok");
            if (!req.header().robot_id().empty() &&
                req.header().robot_id() != robot) {
              response.mutable_status()->set_code(1);
              return response;
            }
            *response.mutable_inventory() = snapshot();
            for (const auto &[id, info] : infos) {
              if ((!req.device_id().empty() && req.device_id() != id) ||
                  (req.category() != d::DEVICE_CATEGORY_UNSPECIFIED &&
                   req.category() != info.category()))
                continue;
              *response.add_devices() = info;
              if (req.include_state()) {
                auto *state = response.add_states();
                if (states.count(id))
                  *state = states.at(id);
                Header(state->mutable_header(), robot, session, sequence);
                state->set_device_id(id);
                state->set_availability(d::DEVICE_AVAILABILITY_OFFLINE);
                state->set_health(
                    openember::msgs::common::v1::HEALTH_STATE_STALE);
                state->set_sample_valid(false);
                for (const auto &r : registry.Snapshot(Now()))
                  if (r.module.endpoint_id == id) {
                    state->set_message(r.reason);
                    state->set_sample_valid(r.ready);
                    if (r.has_progress)
                      state->set_sample_age_ms(r.progress_age_ms);
                    state->set_availability(
                        r.ready              ? d::DEVICE_AVAILABILITY_ONLINE
                        : r.state == "fault" ? d::DEVICE_AVAILABILITY_ERROR
                                             : d::DEVICE_AVAILABILITY_OFFLINE);
                    state->set_health(
                        r.ready ? openember::msgs::common::v1::HEALTH_STATE_OK
                        : r.state == "fault"
                            ? openember::msgs::common::v1::HEALTH_STATE_ERROR
                            : openember::msgs::common::v1::HEALTH_STATE_STALE);
                  }
              }
            }
            return response;
          });
      auto heartbeat =
          node->Advertise<openember::msgs::node::v1::NodeHeartbeat>(
              "/nodes/device_manager/heartbeat");
      auto node_info = node->Advertise<openember::msgs::node::v1::NodeInfo>(
          "/nodes/device_manager/info");
      if (!openember::launch::NotifyReady())
        throw std::runtime_error(
            "device_manager readiness notification failed");
      {
        std::ostringstream message;
        message << "DEVICE_MANAGER_READY modules=" << inventory.modules.size()
                << " robot=" << robot;
        openember::logging::default_logger().info(message.str());
      }
      while (!stopped && openember::Ok()) {
        {
          std::lock_guard<std::mutex> lock(mutex);
          auto s = snapshot();
          publisher.Publish(s);
          openember::msgs::diagnostics::v1::DiagnosticArray array;
          Header(array.mutable_header(), robot, session, sequence);
          for (const auto &check : s.devices()) {
            auto *status = array.add_status();
            Header(status->mutable_header(), robot, session, sequence);
            status->set_name("device_inventory." + check.module_id());
            status->set_node_name("device_manager");
            status->set_hardware_id(check.endpoint_id());
            status->set_message(check.reason());
            namespace diag = openember::msgs::diagnostics::v1;
            status->set_level(
                check.observation_ready() || check.state() == "not_installed" ||
                        (!check.required() && check.state() == "disabled")
                    ? diag::DIAGNOSTIC_LEVEL_OK
                : check.state() == "checking" ? diag::DIAGNOSTIC_LEVEL_STALE
                : check.required()            ? diag::DIAGNOSTIC_LEVEL_ERROR
                                              : diag::DIAGNOSTIC_LEVEL_WARNING);
          }
          diagnostics.Publish(array);
          openember::msgs::node::v1::NodeHeartbeat h;
          Header(h.mutable_header(), robot, session, sequence);
          h.set_node_name("device_manager");
          h.set_instance_id(session);
          h.set_health(openember::msgs::common::v1::HEALTH_STATE_OK);
          h.set_lifecycle_state(
              openember::msgs::lifecycle::v1::LIFECYCLE_STATE_ACTIVE);
          h.set_status_message("device checks; no control authority");
          heartbeat.Publish(h);
          openember::msgs::node::v1::NodeInfo i;
          Header(i.mutable_header(), robot, session, sequence);
          i.set_node_name("device_manager");
          i.set_instance_id(session);
          i.set_process_id(getpid());
          i.set_kind(openember::msgs::node::v1::NODE_KIND_SYSTEM);
          i.add_capabilities("device_inventory");
          i.add_capabilities("device_query");
          i.add_capabilities("startup_checks");
          node_info.Publish(i);
        }
        for (int i = 0; i < 10 && !stopped; ++i)
          std::this_thread::sleep_for(std::chrono::milliseconds(100));
      }
    }
    openember::Shutdown();
    return 0;
  } catch (const std::exception &e) {
    {
      std::ostringstream message;
      message << "device_manager: " << e.what();
      openember::logging::default_logger().error(message.str());
    }
    openember::Shutdown();
    return 1;
  }
}
