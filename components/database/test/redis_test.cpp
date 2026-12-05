#include "openember/database/redis.hpp"
#include <chrono>
#include <functional>
#include <iostream>
#include <thread>
namespace d = openember::database;
using Type = d::RedisReply::Type;
void Check(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
void Reject(const std::function<void()>& action, d::ErrorCode expected, bool unknown = false) {
    try { action(); } catch (const d::Error& e) {
        Check(e.Code() == expected && e.OutcomeUnknown() == unknown, "wrong Redis error classification");
        Check(std::string(e.what()).find("integration-password") == std::string::npos &&
              std::string(e.what()).find("SECRET_PAYLOAD") == std::string::npos, "Redis diagnostic leaked payload");
        return;
    }
    throw std::runtime_error("Redis error was not reported");
}
int main(int argc, char** argv) {
    try {
        Check(argc == 4, "mode, endpoint and test credential required");
        const std::string mode = argv[1];
        d::RedisOptions o; o.command_timeout_ms = 100;
        if (mode == "server" || mode == "recover") {
            o.unix_socket = argv[2]; o.password = argv[3]; o.database = 2;
            o.command_timeout_ms = 1000;
            auto client = d::Redis::Connect(o);
            if (mode == "recover") {
                auto value = client.Command({"GET", "persisted"});
                Check(value.type == Type::String && value.text == "retained", "Redis AOF recovery/database selection");
                return 0;
            }
            auto bad = o; bad.password = "wrong-integration-password";
            Reject([&] { d::Redis::Connect(bad); }, d::ErrorCode::Server);
            Check(client.Command({"PING"}).text == "PONG", "PING failed");
            const std::string key("k\0%", 3), value("v\0\xff", 3);
            Check(client.Command({"SET", key, value}).text == "OK", "binary SET");
            Check(client.Command({"GET", key}).text == value, "binary GET");
            Check(client.Command({"GET", "missing"}).type == Type::Nil, "missing value became empty string");
            client.Command({"SET", "empty", ""});
            auto empty = client.Command({"GET", "empty"}); Check(empty.type == Type::String && empty.text.empty(), "empty became nil");
            Check(client.Command({"INCRBY", "counter", "9007199254740993"}).integer == 9007199254740993LL, "integer lost precision");
            Check(client.Command({"HSET", "hash", "a", "1", "b", "2"}).integer == 2, "hash write");
            Check(client.Command({"HGETALL", "hash"}).elements.size() == 4, "array reply");
            client.Command({"SET", "short", "value", "PX", "20"});
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            Check(client.Command({"GET", "short"}).type == Type::Nil, "TTL did not expire");
            client.Command({"SET", "bad-integer", "text"}); client.Command({"MULTI"});
            client.Command({"INCR", "bad-integer"}); client.Command({"SET", "other", "written"});
            const auto exec = client.Command({"EXEC"});
            Check(exec.type == Type::Array && exec.elements.size() == 2 && exec.elements[0].type == Type::Error &&
                  client.Command({"GET", "other"}).text == "written", "EXEC errors hidden or falsely rolled back");
            bool thread_rejected = false;
            std::thread wrong([&] { try { client.Command({"PING"}); } catch (const d::Error& e) { thread_rejected = e.Code() == d::ErrorCode::Misuse; } });
            wrong.join(); Check(thread_rejected, "cross-thread Redis use accepted");
            Reject([&] { client.Command({"HELLO", "3"}); }, d::ErrorCode::InvalidArgument);
            client.Command({"SET", "persisted", "retained"});
        } else {
            o.port = std::stoi(argv[2]);
            if (mode == "limit") o.max_reply_bytes = 16;
            auto client = d::Redis::Connect(o);
            if (mode == "disconnect" || mode == "malformed") {
                Reject([&] { client.Command({"INCR", "counter"}); }, d::ErrorCode::Connection, true);
                Reject([&] { client.Command({"PING"}); }, d::ErrorCode::Connection);
            } else if (mode == "timeout") {
                Reject([&] { client.Command({"INCR", "counter"}); }, d::ErrorCode::Timeout, true);
                Reject([&] { client.Command({"PING"}); }, d::ErrorCode::Connection);
            } else if (mode == "limit") {
                Reject([&] { client.Command({"GET", "large"}); }, d::ErrorCode::Limit, true);
                Reject([&] { client.Command({"PING"}); }, d::ErrorCode::Connection);
            } else if (mode == "server_error") {
                Reject([&] { client.Command({"GET", "key"}); }, d::ErrorCode::Server);
                Check(client.Command({"PING"}).text == "PONG", "server error poisoned connection");
            } else if (mode == "binary") {
                const std::string key("k\0", 2), value("v\0%", 3);
                Check(client.Command({"SET", key, value}).text == "OK", "binary command");
                Check(client.Command({"GET", key}).text == value, "binary reply");
            } else throw std::runtime_error("unknown Redis test mode");
        }
        std::cout << "Redis " << mode << " passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
