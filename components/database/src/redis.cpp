#include "openember/database/redis.hpp"
#include <hiredis.h>
#include <algorithm>
#include <cerrno>
#include <cctype>
#include <limits>
#include <thread>
#include <utility>

namespace openember::database {
struct Redis::Impl {
    redisContext* context = nullptr;
    std::thread::id owner = std::this_thread::get_id();
    std::size_t max_command, max_bytes, max_elements, max_depth;
    ~Impl() { Close(); }
    void Close() { if (context) redisFree(std::exchange(context, nullptr)); }
    RedisReply Copy(const redisReply& r, std::size_t depth, std::size_t& bytes, std::size_t& elements) {
        if (depth > max_depth || ++elements > max_elements || r.len > max_bytes - bytes)
            throw Error(ErrorCode::Limit, "Redis reply exceeds configured conversion limits", 0, true);
        bytes += r.len;
        RedisReply out;
        switch (r.type) {
            case REDIS_REPLY_NIL: out.type = RedisReply::Type::Nil; break;
            case REDIS_REPLY_STRING: out.type = RedisReply::Type::String; break;
            case REDIS_REPLY_STATUS: out.type = RedisReply::Type::Status; break;
            case REDIS_REPLY_INTEGER: out.type = RedisReply::Type::Integer; out.integer = r.integer; break;
            case REDIS_REPLY_ERROR: out.type = RedisReply::Type::Error; break;
            case REDIS_REPLY_ARRAY:
                out.type = RedisReply::Type::Array;
                if (r.elements > max_elements - elements)
                    throw Error(ErrorCode::Limit, "Redis array exceeds configured conversion limits", 0, true);
                out.elements.reserve(r.elements);
                for (std::size_t i = 0; i < r.elements; ++i)
                    out.elements.push_back(Copy(*r.element[i], depth + 1, bytes, elements));
                break;
            default: throw Error(ErrorCode::Other, "Redis RESP3/streaming reply is unsupported", 0, true);
        }
        if (r.str) out.text.assign(r.str, r.len);
        return out;
    }
};
namespace {
std::string Upper(std::string value) {
    for (char& c : value) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return value;
}
void Validate(const RedisOptions& o) {
    if (o.host.find('\0') != o.host.npos || o.unix_socket.find('\0') != o.unix_socket.npos ||
        (o.unix_socket.empty() && (o.host.empty() || o.port < 1 || o.port > 65535)) ||
        o.database < 0 || (!o.username.empty() && o.password.empty()) ||
        o.connect_timeout_ms < 1 || o.connect_timeout_ms > 60000 ||
        o.command_timeout_ms < 1 || o.command_timeout_ms > 60000 ||
        !o.max_command_bytes || o.max_command_bytes > 64 * 1024 * 1024 ||
        !o.max_reply_bytes || o.max_reply_bytes > 64 * 1024 * 1024 ||
        !o.max_reply_elements || o.max_reply_elements > 1000000 ||
        !o.max_reply_depth || o.max_reply_depth > 128)
        throw Error(ErrorCode::InvalidArgument, "invalid Redis connection options");
}
timeval Timeout(int ms) { return {ms / 1000, (ms % 1000) * 1000}; }
} // namespace
Redis::Redis(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Redis::~Redis() = default;
Redis::Redis(Redis&&) noexcept = default;
Redis& Redis::operator=(Redis&&) noexcept = default;
Redis Redis::Connect(const RedisOptions& o) {
    Validate(o);
    auto p = std::make_unique<Impl>();
    p->max_command = o.max_command_bytes; p->max_bytes = o.max_reply_bytes;
    p->max_elements = o.max_reply_elements; p->max_depth = o.max_reply_depth;
    const auto connect_timeout = Timeout(o.connect_timeout_ms);
    p->context = o.unix_socket.empty() ? redisConnectWithTimeout(o.host.c_str(), o.port, connect_timeout)
                                     : redisConnectUnixWithTimeout(o.unix_socket.c_str(), connect_timeout);
    if (!p->context || p->context->err)
        throw Error(ErrorCode::Connection, "Redis connection failed");
    if (redisSetTimeout(p->context, Timeout(o.command_timeout_ms)) != REDIS_OK)
        throw Error(ErrorCode::Connection, "Redis command timeout configuration failed");
    // Hiredis bounds array parsing; string-size/depth limits below are checked
    // after protocol decoding, not advertised as a total network memory bound.
    p->context->reader->maxelements = static_cast<long long>(o.max_reply_elements);
    Redis out(std::move(p));
    if (!o.password.empty()) {
        const auto reply = o.username.empty() ? out.Command({"AUTH", o.password})
                                             : out.Command({"AUTH", o.username, o.password});
        if (reply.type != RedisReply::Type::Status || reply.text != "OK")
            throw Error(ErrorCode::Connection, "Redis authentication did not succeed");
    }
    if (o.database) {
        const auto reply = out.Command({"SELECT", std::to_string(o.database)});
        if (reply.type != RedisReply::Type::Status || reply.text != "OK")
            throw Error(ErrorCode::Connection, "Redis database selection did not succeed");
    }
    return out;
}
RedisReply Redis::Command(const std::vector<std::string>& args) {
    if (!impl_ || !impl_->context) throw Error(ErrorCode::Connection, "Redis connection is closed");
    if (impl_->owner != std::this_thread::get_id()) throw Error(ErrorCode::Misuse, "Redis connection belongs to another thread");
    if (args.empty() || args.size() > 1024 || args.front().empty())
        throw Error(ErrorCode::InvalidArgument, "Redis command requires 1..1024 arguments");
    const auto command = Upper(args[0]);
    if (command == "HELLO" || command == "SUBSCRIBE" || command == "PSUBSCRIBE" || command == "SSUBSCRIBE" ||
        command == "MONITOR" || command == "SYNC" || command == "PSYNC" || (command == "CLIENT" && args.size() > 1 &&
        (Upper(args[1]) == "REPLY" || Upper(args[1]) == "TRACKING")))
        throw Error(ErrorCode::InvalidArgument, "streaming and RESP3 modes are unsupported by the synchronous RESP2 client");
    std::size_t size = 0;
    std::vector<const char*> values;
    std::vector<std::size_t> sizes;
    for (const auto& a : args) {
        if (a.size() > impl_->max_command - size) throw Error(ErrorCode::Limit, "Redis command exceeds configured size");
        size += a.size(); values.push_back(a.data()); sizes.push_back(a.size());
    }
    auto* raw = static_cast<redisReply*>(redisCommandArgv(impl_->context, static_cast<int>(args.size()), values.data(), sizes.data()));
    if (!raw) {
        const int code = impl_->context->err;
        const bool timed_out = code == REDIS_ERR_TIMEOUT ||
                              (code == REDIS_ERR_IO && (errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT));
        impl_->Close(); // Do not consume a late reply as the next command's result.
        throw Error(timed_out ? ErrorCode::Timeout : ErrorCode::Connection,
                    timed_out ? "Redis command timed out; outcome unknown" : "Redis command connection lost; outcome unknown", code, true);
    }
    std::unique_ptr<redisReply, decltype(&freeReplyObject)> reply(raw, freeReplyObject);
    if (raw->type == REDIS_REPLY_ERROR)
        throw Error(ErrorCode::Server, "Redis server rejected command"); // Never echo command arguments/server payloads.
    try {
        std::size_t bytes = 0, elements = 0;
        return impl_->Copy(*raw, 0, bytes, elements);
    } catch (...) { impl_->Close(); throw; }
}
} // namespace openember::database
