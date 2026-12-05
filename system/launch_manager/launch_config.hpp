#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace openember::launch {

enum class RestartPolicy {
    kNever,
    kOnFailure,
    kAlways,
};

struct RuntimeSpec {
    std::string robot_id = "openember";
    std::map<std::string, std::string> logging_env;
    std::string namespace_name;
    std::string listen_endpoint = "tcp/127.0.0.1:7447";
};

struct ProcessSpec {
    std::string name;
    std::string command;
    std::vector<std::string> args;
    std::map<std::string, std::string> env;
    std::string working_directory;
    std::vector<std::string> depends_on;
    // Still gates initial startup and orderly shutdown. An independent
    // controller may observe provider loss itself without a synthetic SIGTERM.
    bool stop_on_dependency_failure = true;
    bool notify_ready = false;  // readiness: notify uses an inherited private socket.
    RestartPolicy restart = RestartPolicy::kNever;
    std::uint32_t restart_limit = 0;
    std::chrono::milliseconds startup_timeout{3000};
    std::chrono::milliseconds shutdown_timeout{3000};
    // Some physical controllers must wait for an operator after a failed safe
    // shutdown. Their providers stay alive until the controller actually exits.
    bool force_kill_on_shutdown_timeout = true;
    std::chrono::milliseconds heartbeat_timeout{0};
};

struct LaunchConfig {
    RuntimeSpec runtime;
    std::vector<ProcessSpec> processes;
};

LaunchConfig LoadLaunchConfig(const std::string& path,
                              const std::string& openember_bin_dir);

void ValidateLaunchGraph(const std::vector<ProcessSpec>& specs);

const char* RestartPolicyName(RestartPolicy policy);

}  // namespace openember::launch
