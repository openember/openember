/*
 * Copyright (c) 2026, OpenEmber Team
 * SPDX-License-Identifier: Apache-2.0
 */

#include <csignal>
#include <exception>
#include <iostream>
#include <string>
#include <utility>
#include <chrono>
#include <unistd.h>

#include "openember/init.hpp"
#include "openember/launch.hpp"
#include "openember/link/options.hpp"
#include "openember/node.hpp"
#include "openember/services/hardware_interface/hardware_config.hpp"
#include "openember/services/hardware_interface/hardware_interface_app.hpp"

namespace {

volatile std::sig_atomic_t g_stop_signal = 0;

void HandleStopSignal(int signal) {
    g_stop_signal = signal;
}

struct CliOptions {
    std::string config_path;
    std::string connect;
    std::string name;
    bool show_help = false;
};

void PrintUsage(const char* program) {
    std::cout << "Usage: " << program << " [--config <path>] [--connect <locator>]\n"
              << "\n"
              << "Options:\n"
              << "  --config <path>  Load Hardware Interface YAML config\n"
              << "  --connect <locator>  Override the local Link router\n"
              << "  -h, --help       Show this help\n";
}

bool ParseArgs(int argc, char** argv, CliOptions* options) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg(argv[i]);
        if (arg == "-h" || arg == "--help") {
            options->show_help = true;
            return true;
        }
        if (arg == "--connect") {
            if (i+1>=argc || !options->connect.empty()) { std::cerr<<"expected one --connect locator\n"; return false; }
            options->connect=argv[++i]; if (options->connect.empty()) return false;
            continue;
        }
        if (arg == "--name") {
            if (i+1>=argc) return false;
            options->name=argv[++i];
            continue;
        }
        if (arg == "--config") {
            if (i + 1 >= argc) {
                std::cerr << "--config requires a path" << std::endl;
                return false;
            }
            options->config_path = argv[++i];
            continue;
        }
        std::cerr << "unknown argument: " << arg << std::endl;
        return false;
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    CliOptions cli;
    if (!ParseArgs(argc, argv, &cli)) {
        PrintUsage(argv[0]);
        return 2;
    }
    if (cli.show_help) {
        PrintUsage(argv[0]);
        return 0;
    }

    std::signal(SIGINT, HandleStopSignal);
    std::signal(SIGTERM, HandleStopSignal);

    try {
        auto config = openember::services::hardware_interface::DefaultMockConfig();
        if (!cli.config_path.empty()) {
            auto loaded =
                openember::services::hardware_interface::LoadConfigFromFile(
                    cli.config_path);
            if (!loaded.Ok()) {
                std::cerr << "hardware_interface config error: "
                          << loaded.Err().message << std::endl;
                return 2;
            }
            config = std::move(loaded.Value());
            std::cout << "hardware_interface loaded config: "
                      << cli.config_path << std::endl;
        }

        if (!cli.name.empty()) config.node_name=cli.name;
        config.instance_id=config.node_name+"-"+std::to_string(std::chrono::system_clock::now().time_since_epoch().count())+"-"+std::to_string(getpid());
        openember::RuntimeOptions runtime;
        runtime.robot_id=config.robot_id;
        runtime.link=openember::link::LocalClientOptions();
        if (!cli.connect.empty()) runtime.link.connect=cli.connect;
        openember::Init(runtime);
        auto node = openember::CreateNode(config.node_name);

        openember::services::hardware_interface::HardwareInterfaceAppOptions
            app_options;
        app_options.robot_id = config.robot_id;
        app_options.node_name = config.node_name;
        app_options.instance_id = config.instance_id;

        openember::services::hardware_interface::HardwareInterfaceApp app(
            node,
            std::move(config),
            std::move(app_options));

        if (!app.Start()) {
            std::cerr << "hardware_interface failed to start" << std::endl;
            app.Stop();
            openember::Shutdown();
            return 1;
        }

        if (!openember::launch::NotifyReady()) {
            app.Stop(); openember::Shutdown(); return 1;
        }
        app.Spin([] { return g_stop_signal != 0; });
        app.Stop();
        openember::Shutdown();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "hardware_interface failed: " << e.what() << std::endl;
        openember::Shutdown();
        return 1;
    }
}
