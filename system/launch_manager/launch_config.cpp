#include "launch_config.hpp"
#ifdef OPENEMBER_LOG_JOURNAL
#include "openember/logging/journal.hpp"
#endif
#include "openember/device_inventory/inventory.hpp"

#include <stdexcept>
#include <functional>
#include <cstdlib>
#include <filesystem>
#include <set>
#include <optional>

#include <yaml-cpp/yaml.h>

namespace openember::launch {
namespace {

std::string StringValue(const YAML::Node& node,
                        const char* key,
                        const std::string& fallback = {}) {
    if (!node || !node[key]) {
        return fallback;
    }
    return node[key].as<std::string>();
}

std::uint32_t UIntValue(const YAML::Node& node,
                        const char* key,
                        std::uint32_t fallback) {
    if (!node || !node[key]) {
        return fallback;
    }
    return node[key].as<std::uint32_t>();
}

std::string ReplaceAll(std::string value,
                       const std::string& from,
                       const std::string& to) {
    std::string::size_type pos = 0;
    while ((pos = value.find(from, pos)) != std::string::npos) {
        value.replace(pos, from.size(), to);
        pos += to.size();
    }
    return value;
}

std::string ExpandValue(const std::string& value,
                        const std::string& openember_bin_dir) {
    auto expanded = ReplaceAll(value, "${openember.bin}", openember_bin_dir);
    std::size_t pos = 0;
    while ((pos = expanded.find("${env:", pos)) != std::string::npos) {
        const auto end = expanded.find('}', pos);
        if (end == std::string::npos) throw std::runtime_error("unterminated launch environment substitution");
        const auto name = expanded.substr(pos + 6, end - pos - 6);
        const char* env = std::getenv(name.c_str());
        if (name.empty() || !env || !*env) throw std::runtime_error("missing launch environment: " + name);
        expanded.replace(pos, end - pos + 1, env);
        pos += std::string(env).size();
    }
    return expanded;
}

RestartPolicy ParseRestartPolicy(const std::string& value) {
    if (value == "always") {
        return RestartPolicy::kAlways;
    }
    if (value == "on-failure" || value == "on_failure") {
        return RestartPolicy::kOnFailure;
    }
    if (value == "never" || value.empty()) {
        return RestartPolicy::kNever;
    }
    throw std::runtime_error("unsupported restart policy: " + value);
}

std::vector<std::string> ParseArgs(const YAML::Node& node,
                                   const std::string& openember_bin_dir) {
    std::vector<std::string> args;
    if (!node || !node["args"]) {
        return args;
    }

    for (const auto& arg : node["args"]) {
        args.push_back(ExpandValue(arg.as<std::string>(), openember_bin_dir));
    }
    return args;
}

std::map<std::string, std::string> ParseEnv(const YAML::Node& node,
                                            const std::string& openember_bin_dir) {
    std::map<std::string, std::string> env;
    if (!node || !node["env"]) {
        return env;
    }

    const auto env_node = node["env"];
    if (!env_node.IsMap()) {
        throw std::runtime_error("process env must be a map");
    }

    for (const auto& item : env_node) {
        env[item.first.as<std::string>()] =
            ExpandValue(item.second.as<std::string>(), openember_bin_dir);
    }
    return env;
}

}  // namespace

const char* RestartPolicyName(RestartPolicy policy) {
    switch (policy) {
        case RestartPolicy::kAlways:
            return "always";
        case RestartPolicy::kOnFailure:
            return "on-failure";
        case RestartPolicy::kNever:
        default:
            return "never";
    }
}

LaunchConfig LoadLaunchConfig(const std::string& path,
                              const std::string& openember_bin_dir) {
    YAML::Node root;
    try {
        root = YAML::LoadFile(path);
    } catch (const YAML::Exception& e) {
        throw std::runtime_error("failed to load launch file '" + path + "': " + e.what());
    }

    LaunchConfig config;

    const auto runtime = root["runtime"];
    config.runtime.robot_id = StringValue(runtime, "robot_id", config.runtime.robot_id);
    config.runtime.namespace_name = StringValue(runtime, "namespace", config.runtime.namespace_name);
    if (runtime && runtime["link"]) {
        config.runtime.listen_endpoint =
            StringValue(runtime["link"], "listen", config.runtime.listen_endpoint);
    }

    if (runtime && runtime["logging"]) {
#ifdef OPENEMBER_LOG_JOURNAL
        const auto log = runtime["logging"];
        if (!log.IsMap())
            throw std::runtime_error("runtime.logging must be a map");
        const std::set<std::string> keys{"directory", "level",          "rotate_mb",
                                         "backups", "queue_capacity", "max_runs", "max_total_mb"};
        for (const auto &kv : log)
            if (!keys.count(kv.first.as<std::string>()))
                throw std::runtime_error("unknown runtime.logging setting");
        openember::logging::JournalOptions options;
        options.directory = ExpandValue(StringValue(log, "directory"), openember_bin_dir);
        options.robot_id = config.runtime.robot_id;
        options.node_name = "launch_manager";
        options.connect = config.runtime.listen_endpoint;
        options.level = StringValue(log, "level", "info");
        const auto mb = log["rotate_mb"] ? log["rotate_mb"].as<std::size_t>() : 2;
        if (mb < 1 || mb > 64)
            throw std::runtime_error("log rotate_mb must be 1..64");
        options.file_bytes = mb * 1024 * 1024;
        options.backups = log["backups"] ? log["backups"].as<std::size_t>() : 3;
        options.queue_capacity =
            log["queue_capacity"] ? log["queue_capacity"].as<std::size_t>() : 2048;
        options.max_runs = log["max_runs"] ? log["max_runs"].as<std::size_t>() : 20;
        const auto total_mb = log["max_total_mb"] ? log["max_total_mb"].as<std::size_t>() : 256;
        if (total_mb < 16 || total_mb > 4096) throw std::runtime_error("log max_total_mb must be 16..4096");
        options.max_total_bytes = total_mb * 1024 * 1024;
        openember::logging::ValidateJournalOptions(options);
        config.runtime.logging_env = {
            {"OPENEMBER_LOG_DIR", options.directory},
            {"OPENEMBER_LOG_ROBOT", options.robot_id},
            {"OPENEMBER_LOG_CONNECT", options.connect},
            {"OPENEMBER_LOG_NODE", options.node_name},
            {"OPENEMBER_LOG_LEVEL", options.level},
            {"OPENEMBER_LOG_ROTATE_MB", std::to_string(mb)},
            {"OPENEMBER_LOG_BACKUPS", std::to_string(options.backups)},
            {"OPENEMBER_LOG_QUEUE", std::to_string(options.queue_capacity)},
            {"OPENEMBER_LOG_MAX_RUNS", std::to_string(options.max_runs)},
            {"OPENEMBER_LOG_TOTAL_MB", std::to_string(total_mb)}};
#else
        throw std::runtime_error("managed logging requires public message support");
#endif
    }
    const auto nodes = root["nodes"];
    const auto launch_dir = std::filesystem::absolute(path).parent_path().string();
    std::optional<openember::device_inventory::Inventory> inventory;
    std::string inventory_path, inventory_override;
    const auto resolve = [&](const std::string& value) {
        const auto expanded = ReplaceAll(ExpandValue(value, openember_bin_dir), "${launch.dir}", launch_dir);
        return std::filesystem::absolute(std::filesystem::path(launch_dir) / expanded).lexically_normal().string();
    };
    if (runtime && runtime["device_inventory"]) {
        inventory_path = resolve(runtime["device_inventory"].as<std::string>());
        if (runtime["device_inventory_override"])
            inventory_override = resolve(runtime["device_inventory_override"].as<std::string>());
        inventory = openember::device_inventory::Load(inventory_path, inventory_override);
        if (inventory->robot_id != config.runtime.robot_id)
            throw std::runtime_error("launch/inventory robot identity mismatch");
    } else if (runtime && runtime["device_inventory_override"]) {
        throw std::runtime_error("device_inventory_override requires device_inventory");
    }
    if (!nodes || !nodes.IsSequence()) {
        throw std::runtime_error("launch file must contain a 'nodes' sequence");
    }

    for (const auto& node : nodes) {
        const openember::device_inventory::Module* module = nullptr;
        if (node["device_module"]) {
            if (!inventory) throw std::runtime_error("device_module requires runtime.device_inventory");
            module = &inventory->Find(node["device_module"].as<std::string>());
            if (StringValue(node, "name") != module->owner)
                throw std::runtime_error("device module owner does not match launch node");
            // Do not resolve credentials or environment for absent hardware.
            if (!module->installed || !module->enabled) continue;
        }
        ProcessSpec spec;
        spec.name = StringValue(node, "name");
        spec.command = ExpandValue(StringValue(node, "command"), openember_bin_dir);
        spec.args = ParseArgs(node, openember_bin_dir);
        if (module) for (auto& arg : spec.args) arg = ReplaceAll(arg, "${device.config}", module->config);
        if (node["inventory_manager"] && node["inventory_manager"].as<bool>()) {
            if (!inventory) throw std::runtime_error("inventory_manager requires runtime.device_inventory");
            for (const auto& arg : spec.args)
                if (arg == "--config" || arg == "--override") throw std::runtime_error("inventory_manager config is supplied by launch");
            spec.args.insert(spec.args.end(), {"--config", inventory_path});
            if (!inventory_override.empty()) spec.args.insert(spec.args.end(), {"--override", inventory_override});
        }
        spec.env = ParseEnv(node, openember_bin_dir);
        for (const auto &kv : config.runtime.logging_env)
            spec.env.emplace(kv);
        if (!config.runtime.logging_env.empty()) {
            spec.env["OPENEMBER_LOG_NODE"] = spec.name;
            spec.env["OPENEMBER_LOG_ROBOT"] = config.runtime.robot_id;
        }
        spec.working_directory =
            ExpandValue(StringValue(node, "working_directory"), openember_bin_dir);
        const auto readiness = StringValue(node, "readiness", "process");
        if (readiness != "process" && readiness != "notify")
            throw std::runtime_error("unsupported readiness: " + readiness);
        spec.notify_ready = readiness == "notify";
        if (node["depends_on"]) {
            if (!node["depends_on"].IsSequence())
                throw std::runtime_error("depends_on must be a sequence");
            for (const auto& dependency : node["depends_on"])
                spec.depends_on.push_back(dependency.as<std::string>());
        }
        spec.command = ReplaceAll(spec.command, "${launch.dir}", launch_dir);
        spec.working_directory = ReplaceAll(spec.working_directory, "${launch.dir}", launch_dir);
        for (auto& arg : spec.args) arg = ReplaceAll(arg, "${launch.dir}", launch_dir);
        for (auto& item : spec.env) item.second = ReplaceAll(item.second, "${launch.dir}", launch_dir);
        spec.restart = ParseRestartPolicy(StringValue(node, "restart", "never"));
        spec.restart_limit = UIntValue(node, "restart_limit", spec.restart_limit);
        spec.startup_timeout =
            std::chrono::milliseconds(UIntValue(node, "startup_timeout_ms", 3000));
        spec.shutdown_timeout =
            std::chrono::milliseconds(UIntValue(node, "shutdown_timeout_ms", 3000));
        if(node["force_kill_on_shutdown_timeout"])
            spec.force_kill_on_shutdown_timeout=node["force_kill_on_shutdown_timeout"].as<bool>();
        if(node["stop_on_dependency_failure"])
            spec.stop_on_dependency_failure=node["stop_on_dependency_failure"].as<bool>();
        spec.heartbeat_timeout =
            std::chrono::milliseconds(UIntValue(node, "heartbeat_timeout_ms", 0));

        if (spec.name.empty()) {
            throw std::runtime_error("launch node is missing required field: name");
        }
        if (spec.command.empty()) {
            throw std::runtime_error("launch node '" + spec.name +
                                     "' is missing required field: command");
        }

        config.processes.push_back(std::move(spec));
    }

    if (inventory) for (const auto& module : inventory->modules) {
        if (!module.installed || !module.enabled) continue;
        bool found = false;
        for (const auto& spec : config.processes) if (spec.name == module.owner) found = true;
        if (!found) throw std::runtime_error("installed module has no launch owner: " + module.id);
    }

    ValidateLaunchGraph(config.processes);
    return config;
}

void ValidateLaunchGraph(const std::vector<ProcessSpec>& specs) {
    std::map<std::string, const ProcessSpec*> names;
    for (const auto& spec : specs) {
        if (spec.name.empty() || spec.command.empty() || !names.emplace(spec.name, &spec).second)
            throw std::runtime_error("launch process names must be nonempty and unique");
        if (spec.notify_ready && spec.startup_timeout.count() <= 0)
            throw std::runtime_error("notify readiness requires a positive startup timeout");
    }
    std::map<std::string, int> visited;
    std::function<void(const std::string&)> visit = [&](const std::string& name) {
        if (!names.count(name)) throw std::runtime_error("unknown launch dependency: " + name);
        if (visited[name] == 1) throw std::runtime_error("cyclic launch dependency: " + name);
        if (visited[name] == 2) return;
        visited[name] = 1;
        std::set<std::string> unique;
        for (const auto& dependency : names.at(name)->depends_on) {
            if (!unique.insert(dependency).second)
                throw std::runtime_error("duplicate launch dependency: " + dependency);
            visit(dependency);
        }
        visited[name] = 2;
    };
    for (const auto& item : names) visit(item.first);
}
}  // namespace openember::launch
