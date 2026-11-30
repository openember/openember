// Copyright (c) 2026, OpenEmber Team. SPDX-License-Identifier: Apache-2.0
#include "openember/logging/journal.hpp"
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sys/file.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
using namespace openember::logging;
void Check(bool b, const char *why) {
  if (!b)
    throw std::runtime_error(why);
}
int main() {
  const auto dir = "/tmp/oe-runs-" + std::to_string(getpid());
  try {
    JournalOptions o;
    o.directory = dir;
    o.robot_id = "ROBOT";
    o.node_name = "test";
    o.boot_id = HostBootId();
    o.max_runs = 2;
    auto path = [&](const std::string &id) {
      return std::filesystem::path(dir) / "ROBOT" / id;
    };
    o.run_id = "old-one";
    {
      RunRecorder r(o, "test.launch.yaml", "1.0");
      r.Finish(0, "test stop", 0);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    o.run_id = "old-two";
    {
      RunRecorder r(o, "test.launch.yaml", "1.0");
      r.Finish(1, "launch failure", 2);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    o.run_id = "active";
    auto active = std::make_unique<RunRecorder>(o, "test.launch.yaml", "1.0");
    Check(!std::filesystem::exists(path("old-one")), "retention count ignored");
    auto runs = ListRuns(dir, "ROBOT");
    Check(runs.runs.size() == 2 && runs.runs[0].state == "running",
          "active run absent");
    Check(runs.runs[1].state == "failed" && runs.runs[1].node_failures == 2,
          "failure metadata lost");
    bool denied = false;
    try {
      RunRecorder duplicate(o, "x", "x");
    } catch (...) {
      denied = true;
    }
    Check(denied, "duplicate run manager accepted");
    // The exporter is separate from QueryLogs' 1000-record limit.
    Record row;
    row.ts_ms = 1000;
    row.pid = getpid();
    row.robot_id = o.robot_id;
    row.node_name = "worker";
    row.instance = "node-one";
    row.level = "info";
    row.logger = "worker";
    row.run_id = o.run_id;
    row.boot_id = o.boot_id;
    {
      std::ofstream out(path("active") / "worker.jsonl");
      for (int i = 1; i <= 1250; ++i) {
        row.sequence = i;
        row.message = "message " + std::to_string(i);
        out << RecordJson(row) << '\n';
      }
      out << "unfinished";
    }
    LogQuery q;
    q.directory = dir;
    q.robot_id = "ROBOT";
    q.run_id = "active";
    q.limit = 1000;
    Check(QueryLogs(q).records.size() == 1000 &&
              !QueryLogs(q).next_cursor.empty(),
          "bounded query changed");
    q.run_id = "old-two";
    Check(QueryLogs(q).records.empty(), "run filter leaked records");
    bool bounded = false;
    try {
      ExportRun(dir, "ROBOT", "active", 1024);
    } catch (...) {
      bounded = true;
    }
    Check(bounded, "unbounded export accepted");
    bool cancelled = false;
    try {
      ExportRun(dir, "ROBOT", "active", 1024 * 1024, 15000,
                [] { return true; });
    } catch (...) {
      cancelled = true;
    }
    Check(cancelled, "export cancellation ignored");
    auto archive = ExportRun(dir, "ROBOT", "active");
    Check(archive.bytes > 1000, "export empty");
    // Keep an active writer despite a tighter completed-run retention policy.
    o.max_runs = 1;
    PruneRuns(o);
    Check(std::filesystem::exists(path("active")), "active run deleted");
    Check(!std::filesystem::exists(path("old-two")),
          "completed run not pruned");
    active->Finish(0, "normal stop", 0);
    active.reset();
    const int lease =
        open((path("active") / "retain.lock").c_str(), O_RDWR | O_CLOEXEC);
    Check(lease >= 0 && !flock(lease, LOCK_SH | LOCK_NB),
          "retention fixture lease");
    o.run_id = "while-exporting";
    {
      RunRecorder next(o, "next", "1");
      Check(std::filesystem::exists(path("active")),
            "leased export directory deleted");
      close(lease);
      PruneRuns(o);
      Check(!std::filesystem::exists(path("active")),
            "released export directory not pruned");
      next.Finish(0, "done", 0);
    }

    // Abrupt exit leaves an unconfirmed result, not a guessed crash reason.
    const auto child = fork();
    if (!child) {
      o.run_id = "abrupt";
      RunRecorder r(o, "abrupt", "1");
      _exit(0);
    }
    int status;
    waitpid(child, &status, 0);
    Check(WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "abrupt fixture failed");
    runs = ListRuns(dir, "ROBOT");
    Check(runs.runs.size() == 1 && runs.runs[0].state == "unconfirmed",
          "unconfirmed exit mislabeled");
    // A previous active run/export lease must not be removed even if its
    // manager died.
    o.run_id = "large";
    o.max_runs = 20;
    o.max_total_bytes = 16 * 1024 * 1024;
    {
      RunRecorder r(o, "large", "1");
      std::ofstream large(path("large") / "worker.jsonl");
      large.seekp(17 * 1024 * 1024);
      large.put('\n');
      r.Finish(0, "done", 0);
    }
    o.run_id = "after-large";
    {
      RunRecorder r(o, "after-large", "1");
      Check(!std::filesystem::exists(path("large")),
            "total-byte retention ignored");
      r.Finish(0, "done", 0);
    }
    bool traversal = false;
    try {
      ExportRun(dir, "ROBOT", "../bad");
    } catch (...) {
      traversal = true;
    }
    Check(traversal, "export traversal accepted");
    std::cout << archive.path << '\n';
    std::filesystem::remove_all(dir);
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    std::filesystem::remove_all(dir);
    return 1;
  }
}
