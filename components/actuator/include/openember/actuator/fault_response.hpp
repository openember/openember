#pragma once

namespace openember::actuator {

// A control response is independent of the severity used for logs/events.
// Products classify trusted evidence; these values are not remote permissions.
enum class FaultAction { kReportOnly, kStopAndHold, kDisable };
enum class FaultScope { kNone, kJoint, kBus, kController };

struct FaultResponse {
    // An unclassified fault must not silently become a disable request.
    FaultAction action = FaultAction::kStopAndHold;
    FaultScope scope = FaultScope::kController;
    bool latched = false;

    constexpr bool StopsWork() const noexcept {
        return action != FaultAction::kReportOnly;
    }
};

// This describes the required action, not an execution acknowledgement.
// StopAndHold needs an independently live, bounded local controller. A failed
// handover does not authorize an implicit escalation to Disable. A joint/bus
// response must not implicitly disable the remaining controller resources.

} // namespace openember::actuator
