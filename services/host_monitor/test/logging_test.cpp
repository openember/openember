#include "host_logging.hpp"
#include <stdexcept>
using namespace openember::host_monitor;
void Check(bool ok) { if (!ok) throw std::runtime_error("host log policy failed"); }
int main() {
    ResourceLogPolicy policy;
    HostSample sample;
    sample.uptime_valid = sample.memory.valid = sample.load_valid = true;
    Check(policy.Observe(sample, true).empty()); // Expected first CPU window.
    sample.cpu.valid = true;
    auto events = policy.Observe(sample, true);
    Check(events.size() == 1 && !events[0].warning && events[0].message.find("initial") == 0);
    for (int i = 0; i < 100; ++i) Check(policy.Observe(sample, true).empty());
    sample.cpu.valid = sample.memory.valid = false;
    events = policy.Observe(sample, false);
    Check(events.size() == 2 && events[0].warning && events[1].warning);
    Check(events[0].message.find("cpu=unavailable mem_used=unavailable") != std::string::npos);
    for (int i = 0; i < 100; ++i) Check(policy.Observe(sample, false).empty());
    sample.cpu.valid = sample.memory.valid = true;
    events = policy.Observe(sample, true);
    Check(events.size() == 2 && !events[0].warning && !events[1].warning);
    Check(policy.Observe(sample, true).empty());
    ResourceLogPolicy failed_start;
    sample.memory.valid = false;
    Check(failed_start.Observe(sample, true).size() == 1);
    sample.memory.valid = true;
    events = failed_start.Observe(sample, true);
    Check(events.size() == 1 && events[0].message.find("recovered") != std::string::npos);
    ResourceLogPolicy frozen_cpu;
    sample.cpu.valid = false;
    Check(frozen_cpu.Observe(sample, true).empty());
    Check(frozen_cpu.Observe(sample, true).size() == 1); // Warmup cannot hide a persistent fault.
}
