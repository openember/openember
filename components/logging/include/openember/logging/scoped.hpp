// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "openember/logging/logger.hpp"

namespace openember::logging {
// Declare once at entry to main, before logging starts. This also covers early
// returns and catch handlers, and releases legacy sinks before main-thread TLS.
class DeinitGuard {
public:
    DeinitGuard() = default;
    ~DeinitGuard() { if (is_initialized()) deinit(); }
    DeinitGuard(const DeinitGuard&) = delete;
    DeinitGuard& operator=(const DeinitGuard&) = delete;
};
}  // namespace openember::logging
