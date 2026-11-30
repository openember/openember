#pragma once
#include "openember/msgs/sensor/v1/uwb.pb.h"
#include "openember/sensor/uwb.hpp"
#include "openember/services/hardware_interface/endpoint.hpp"
#include "openember/services/hardware_interface/message_header_context.hpp"
#include <memory>
namespace openember::services::hardware_interface {
// Factory takes sole ownership; custom product drivers need not modify HI.
std::unique_ptr<HardwareEndpoint> MakeUwbEndpoint(EndpointConfig config, EndpointContext context,
                                                  std::unique_ptr<sensor::IUwb> driver);
openember::msgs::sensor::v1::UwbObservation ToProto(const sensor::UwbSample &sample,
                                                    const MessageHeaderContext &context);
} // namespace openember::services::hardware_interface
