// Copyright (c) 2026, OpenEmber Team. SPDX-License-Identifier: Apache-2.0
#include "openember/logging/journal.hpp"
#include "openember/transport/session.hpp"
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sys/file.h>
#include <thread>
#include <unistd.h>
using namespace openember::logging;
void Check(bool ok, const char *why) {
  if (!ok)
    throw std::runtime_error(why);
}
volatile std::sig_atomic_t stop = 0;
void Stop(int) { stop = 1; }
void Submit(Level level, const std::string &msg) {
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!ManagedWrite(level, "test-logger", "test", msg)) {
    if (std::chrono::steady_clock::now() > until)
      throw std::runtime_error("journal queue did not accept record");
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}
int main(int argc, char **argv) {
  try {
    const std::string test = argc > 1 ? argv[1] : "storage";
    if (test == "shutdown") {
      // Exercise main-thread middleware TLS as real nodes do, while logging
      // owns a separate session on its worker. Return through static cleanup.
      openember::transport::SessionOptions options;
      options.mode = openember::transport::ZenohMode::kRouter;
      options.robot_id = "LOG_TEST";
      options.listen = std::getenv("OPENEMBER_LOG_CONNECT");
      openember::transport::Session router(options);
      Check(router.Open().Ok(), "shutdown test router unavailable");
      init("shutdown");
      Submit(Level::Info, "shutdown marker");
      Check(FlushManaged(5000), "shutdown flush timed out");
      Check(ManagedStatus().publish_errors == 0,
            "shutdown publisher not exercised");
      return 0;
    }
    if (test == "restart-once") {
      signal(SIGTERM, Stop);
      init("fixture");
      Check(argc > 2, "restart marker required");
      const bool first = !std::filesystem::exists(argv[2]);
      if (first) {
        std::ofstream marker(argv[2]);
        marker << "started";
      }
      Submit(first ? Level::Error : Level::Info,
             first ? "intentional restart failure" : "restarted successfully");
      FlushManaged();
      if (first)
        return 7;
      while (!stop)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
      return 0;
    }
    if (test == "produce") {
      signal(SIGTERM, Stop);
      signal(SIGINT, Stop);
      init("fixture");
      std::cout << "CONSOLE_START fixture" << std::endl;
      std::cerr << "RAW_STDERR_MARKER fixture" << std::endl;
      for (int i = 0; i < 200 && !stop; ++i) {
        ManagedWrite(i % 3 ? Level::Info : Level::Warn, "fixture", "",
                     "journal marker " + std::to_string(i));
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
      }
      FlushManaged();
      return 0;
    }
    const auto dir = "/tmp/oe-journal-" + std::to_string(getpid());
    const auto folder = dir + "/LOG_TEST/" + StandaloneRunId();
    setenv("OPENEMBER_LOG_DIR", dir.c_str(), 1);
    setenv("OPENEMBER_LOG_ROBOT", "LOG_TEST", 1);
    setenv("OPENEMBER_LOG_NODE", "node", 1);
    setenv("OPENEMBER_LOG_CONNECT", "", 1);
    setenv("OPENEMBER_LOG_ROTATE_MB", "1", 1);
    setenv("OPENEMBER_LOG_BACKUPS", "2", 1);
    if (test == "levels") {
      setenv("OPENEMBER_LOG_LEVEL", "error", 1);
      init("node");
      default_logger().info("filtered default info");
      default_logger().error("accepted default error");
      auto config = LoggerConfig::from_build_defaults("override");
      config.log_level = "warn";
      config.enable_stdout = false;
      Logger custom(config);
      custom.warn("accepted explicit warn");
      custom.debug("filtered explicit debug");
      Check(FlushManaged(), "level flush timed out");
      LogQuery q;
      q.directory = dir;
      q.robot_id = "LOG_TEST";
      const auto page = QueryLogs(q);
      Check(page.records.size() == 2,
            "runtime or explicit level filtering changed");
      Check(page.records[0].level == "warn" && page.records[1].level == "error",
            "explicit logger threshold lost");
      std::cout << "journal: runtime and explicit logger thresholds passed\n";
      return 0;
    }
    if (test == "failure") {
      setenv("OPENEMBER_LOG_DIR", "/proc/openember-log-unwritable", 1);
      Submit(Level::Error, "failure evidence");
      Check(FlushManaged(), "failure flush timed out");
      Check(ManagedStatus().write_errors > 0, "write failure was hidden");
      return 0;
    }
    if (test == "lock") {
      std::filesystem::create_directories(folder);
      int fd = open((folder + "/node.lock").c_str(), O_CREAT | O_RDWR, 0600);
      Check(fd >= 0 && !flock(fd, LOCK_EX | LOCK_NB), "test lock");
      Submit(Level::Info, "must not write into another owner's file");
      FlushManaged();
      Check(ManagedStatus().write_errors > 0, "duplicate node writer accepted");
      close(fd);
      return 0;
    }
    for (int i = 0; i < 850; ++i)
      Submit(i % 3 ? Level::Info : Level::Warn,
             "rotation marker " + std::to_string(i) + std::string(4000, 'x'));
    Submit(Level::Error, "terminal marker");
    Check(FlushManaged(5000), "storage flush");
    LogQuery q;
    q.directory = dir;
    q.robot_id = "LOG_TEST";
    q.budget_ms = 1000;
    q.node = "node";
    q.limit = 5;
    auto first = QueryLogs(q);
    Check(first.available && !first.records.empty(), "no persisted records");
    Check(first.records.front().message.find("terminal marker") !=
              std::string::npos,
          "latest marker lost");
    Check(first.records.front().pid == getpid() &&
              first.records.front().instance.find("log-") == 0,
          "source identity absent");
    Check(!first.next_cursor.empty(), "pagination cursor absent");
    q.before = first.next_cursor;
    auto second = QueryLogs(q);
    for (const auto &a : first.records)
      for (const auto &b : second.records)
        Check(a.sequence != b.sequence, "pagination duplicated records");
    q.before.clear();
    q.text = "terminal marker";
    q.min_level = "error";
    auto filtered = QueryLogs(q);
    Check(filtered.records.size() == 1, "combined filter failed");
    q.since_ms = filtered.records.front().ts_ms + 1;
    Check(QueryLogs(q).records.empty(), "time filter ignored");
    q.since_ms = 0;
    q.text.clear();
    q.min_level.clear();
    std::size_t files = 0;
    for (const auto &p : std::filesystem::directory_iterator(folder))
      if (p.path().extension() == ".jsonl") {
        ++files;
        Check(p.file_size() <= 1024 * 1024, "rotation size bound exceeded");
      }
    Check(files == 3, "backup retention bound wrong");
    Check(RecordJson(first.records.front()).find("\"origin\"") ==
              std::string::npos,
          "obsolete origin field serialized");
    auto named = first.records.front();
    named.node_name = "sensor.2";
    named.message = "dotted node marker";
    std::ofstream(folder + "/sensor.2.jsonl") << RecordJson(named) << "\n";
    named.sequence += 1;
    std::ofstream(folder + "/sensor.2.1.jsonl") << RecordJson(named) << "\n";
    // A filename must match its record's node, including in an all-node query.
    named.sequence += 1;
    std::ofstream(folder + "/wrong.jsonl") << RecordJson(named) << "\n";
    q.node.clear();
    q.text = named.message;
    Check(QueryLogs(q).records.size() == 2,
          "all-node filename validation failed");
    q.node = "sensor.2";
    Check(QueryLogs(q).records.size() == 2,
          "dotted node or backup filter failed");
    q.node = "sensor";
    Check(QueryLogs(q).records.empty(),
          "numeric node suffix mistaken for backup");
    q.node = "node";
    q.text.clear();
    std::ofstream(folder + "/node.16.jsonl") << "not-json\n";
    Check(symlink("/etc/passwd", (folder + "/escape.jsonl").c_str()) == 0,
          "symlink fixture failed");
    auto malformed = QueryLogs(q);
    Check(malformed.invalid_records > 0, "invalid records not counted");
    q.limit = 0;
    bool rejected = false;
    try {
      QueryLogs(q);
    } catch (...) {
      rejected = true;
    }
    Check(rejected, "unbounded query accepted");
    q.limit = 5;
    q.node = "../outside";
    rejected = false;
    try {
      QueryLogs(q);
    } catch (...) {
      rejected = true;
    }
    Check(rejected, "path-shaped node accepted");
    q.node = "node";
    q.before = "xyz";
    rejected = false;
    try {
      QueryLogs(q);
    } catch (...) {
      rejected = true;
    }
    Check(rejected, "invalid cursor accepted");
    q.before.clear();
    q.scan_bytes = 1024;
    Check(QueryLogs(q).partial, "bounded scan claims complete results");
    std::cout << "journal: persistence, rotation, identity, filters, "
                 "pagination and bounded traversal passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
