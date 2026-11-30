#pragma once
#include "openember/sensor/diagnostics.hpp"
#include "openember/sensor/uwb/driver_registry.hpp"
#include <memory>
namespace openember::sensor {
// Passive receive only. ONE1000/UT200-TD must already be bound and ranging.
// A future manager may add optional device configuration/upgrade interfaces;
// neither is implemented or advertised by this driver.
class One1000Uwb final : public IUwb, public ISensorDiagnostics {
  public:
    explicit One1000Uwb(UwbDriverConfig config);
    ~One1000Uwb() override;
    const SensorInfo &Info() const override;
    hardware::DeviceStatus Status() const override;
    hardware::Result<void> Start() override;
    void Stop() noexcept override;
    UwbCapabilities Capabilities() const override;
    hardware::Result<UwbSample> ReadSample(std::chrono::milliseconds timeout) override;
    std::vector<DiagnosticCounter> ReadDiagnostics() const override;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace openember::sensor
