#pragma once
#include "openember/database/error.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace openember::database {
struct RedisOptions {
    std::string host = "127.0.0.1";
    int port = 6379;
    std::string unix_socket; // If set, use a local Unix socket instead of TCP.
    std::string username, password;
    int database = 0;
    int connect_timeout_ms = 1000, command_timeout_ms = 1000;
    std::size_t max_command_bytes = 1024 * 1024;
    std::size_t max_reply_bytes = 4 * 1024 * 1024;
    std::size_t max_reply_elements = 4096, max_reply_depth = 32;
};
struct RedisReply {
    enum class Type { Nil, String, Status, Integer, Array, Error };
    Type type = Type::Nil;
    std::string text; // Binary-safe, also holds nested EXEC error replies.
    std::int64_t integer = 0;
    std::vector<RedisReply> elements;
};
// Optional, synchronous RESP2 client. One owning thread; no reconnect or command
// retry. Redis server deployment and RDB/AOF policy remain product responsibilities.
class Redis {
 public:
    static Redis Connect(const RedisOptions& options = {});
    ~Redis();
    Redis(Redis&&) noexcept;
    Redis& operator=(Redis&&) noexcept;
    Redis(const Redis&) = delete;
    Redis& operator=(const Redis&) = delete;
    RedisReply Command(const std::vector<std::string>& arguments);
 private:
    struct Impl;
    explicit Redis(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
} // namespace openember::database
