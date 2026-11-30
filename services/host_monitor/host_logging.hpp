/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include "host_sampler.hpp"
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace openember::host_monitor {
inline std::string ResourceSummary(const HostSample& sample) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(1) << "cpu=";
    if (sample.cpu.valid) out << sample.cpu.usage_ratio * 100.0 << '%';
    else out << "unavailable";
    out << " mem_used=";
    if (sample.memory.valid) out << sample.memory.used_bytes << '/' << sample.memory.total_bytes;
    else out << "unavailable";
    out << " load1=";
    if (sample.load_valid) out << std::setprecision(2) << sample.load1;
    else out << "unavailable";
    return out.str();
}

struct ResourceLogEvent {
    bool warning;
    std::string message;
};

// Event logging is separate from sampling/publication: repeated faults are quiet.
// Occupancy thresholds are deliberately not inferred from the measured values.
class ResourceLogPolicy {
 public:
    std::vector<ResourceLogEvent> Observe(const HostSample& sample, bool published) {
        std::vector<ResourceLogEvent> events;
        const auto summary = ResourceSummary(sample);
        std::string faults;
        const auto fault = [&](bool valid, const char* name) {
            if (!valid) { if (!faults.empty()) faults += ','; faults += name; }
        };
        fault(sample.uptime_valid, "uptime");
        // CPU utilization needs two counter snapshots; only the first is warmup.
        fault(first_ || sample.cpu.valid, "cpu");
        fault(sample.memory.valid, "memory");
        fault(sample.load_valid, "load");
        fault(!sample.disks_sampled || sample.disks_valid, "disks");
        const bool recovered = faults.empty() && !faults_.empty();
        if (faults != faults_) {
            events.push_back({!faults.empty(),
                (faults.empty() ? "host sampling recovered" : "host sampling unavailable: " + faults) +
                "; " + summary});
            faults_ = faults;
        }
        if (!initial_ && sample.uptime_valid && sample.cpu.valid && sample.memory.valid) {
            if (!recovered) events.push_back({false, "initial host resources; " + summary});
            initial_ = true;
        }
        if (published == publish_failed_) {
            publish_failed_ = !published;
            events.push_back({!published,
                std::string(published ? "host resource publication recovered" : "host resource publication failed") +
                "; " + summary});
        }
        first_ = false;
        return events;
    }
 private:
    bool first_ = true, initial_ = false, publish_failed_ = false;
    std::string faults_;
};
}  // namespace openember::host_monitor
