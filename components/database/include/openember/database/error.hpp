#pragma once
#include <stdexcept>
#include <string>
#include <utility>

namespace openember::database {
enum class ErrorCode { InvalidArgument, Misuse, Busy, Constraint, ReadOnly, Corrupt, Io,
                       Connection, Timeout, Server, Limit, Other };
class Error : public std::runtime_error {
 public:
    Error(ErrorCode code, std::string message, int native_code = 0, bool outcome_unknown = false)
        : std::runtime_error(std::move(message)), code_(code), native_(native_code), unknown_(outcome_unknown) {}
    ErrorCode Code() const noexcept { return code_; }
    int NativeCode() const noexcept { return native_; }
    // A Redis command may have reached the server before its reply was lost.
    bool OutcomeUnknown() const noexcept { return unknown_; }
 private:
    ErrorCode code_;
    int native_;
    bool unknown_;
};
} // namespace openember::database
