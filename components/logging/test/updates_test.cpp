// Copyright (c) 2026, OpenEmber Team. SPDX-License-Identifier: Apache-2.0
#include "openember/logging/journal.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <unistd.h>
using namespace openember::logging;
void Check(bool value, const char *why) { if (!value) throw std::runtime_error(why); }
int main() {
  const auto dir = "/tmp/oe-log-updates-" + std::to_string(getpid());
  try {
    JournalOptions options;options.directory = dir;options.robot_id = "ROBOT";
    options.node_name = "worker";options.run_id = "test-run";options.boot_id = HostBootId();
    RunRecorder run(options, "fixture", "test");
    const auto folder = std::filesystem::path(dir) / "ROBOT" / "test-run";
    Record row;row.robot_id = "ROBOT";row.run_id = "test-run";row.boot_id = options.boot_id;
    row.node_name = "worker";row.instance = "instance";row.pid = getpid();row.logger = "test";
    row.level = "info";row.ts_ms = 1000;row.sequence = 1;row.message = "startup";
    const auto file = folder / "worker.jsonl";
    auto append = [&](const Record &r, const std::filesystem::path &path) {
      std::ofstream out(path, std::ios::app);out << RecordJson(r) << '\n';
    };
    append(row, file);
    row.sequence = 2;row.ts_ms = 900;row.message = "late old timestamp";
    const auto line = RecordJson(row);
    { std::ofstream out(file, std::ios::app);out << line.substr(0, 20); }
    LogQuery q;q.directory = dir;q.robot_id = "ROBOT";q.run_id = "test-run";
    q.limit = 2;q.budget_ms = 1000;
    const auto baseline = ReadLogUpdates(q);
    Check(baseline.available && baseline.records.empty() && !baseline.cursor.empty(), "baseline must precede history query");
    Check(baseline.nodes == std::vector<std::string>{"worker"}, "node discovery needs retained file identity");
    auto page = ReadLogUpdates(q, baseline.cursor);
    Check(page.records.empty() && !page.has_more, "unfinished line must wait without spinning");
    { std::ofstream out(file, std::ios::app);out << line.substr(20) << '\n'; }
    page = ReadLogUpdates(q, page.cursor);
    Check(page.records.size() == 1 && page.records[0].sequence == 2, "late or partial record lost");
    Check(page.records[0].ts_ms == 900, "timestamp must not be the follow cursor");
    auto cursor = page.cursor;
    for (int i = 3; i <= 9; ++i) { row.sequence = i;append(row, file); }
    std::set<std::uint64_t> seen;
    for (int i = 0; i < 10; ++i) {
      page = ReadLogUpdates(q, cursor);cursor = page.cursor;
      Check(page.records.size() <= 2, "page bound ignored");
      for (const auto &r : page.records) Check(seen.insert(r.sequence).second, "cursor repeated a record");
      if (!page.has_more) break;
    }
    Check(seen.size() == 7 && seen.count(3) && seen.count(9), "bounded backlog lost records");
    page = ReadLogUpdates(q, cursor);cursor = page.cursor;
    Check(page.scanned_bytes == 0 && page.records.empty(), "idle follow rescanned file contents");
    // Rename rotation preserves the tracked inode; a new current file starts at zero.
    row.sequence = 10;append(row, file);
    std::filesystem::rename(file, folder / "worker.1.jsonl");
    row.sequence = 11;append(row, file);
    page = ReadLogUpdates(q, cursor);cursor = page.cursor;
    Check(!page.partial && page.records.size() == 2 && page.records[0].sequence == 11 && page.records[1].sequence == 10, "rotation skipped or replayed retained bytes");
    row.node_name = "sensor.2";row.sequence = 1;row.ts_ms = 1500;
    append(row, folder / "sensor.2.jsonl");
    page = ReadLogUpdates(q, cursor);cursor = page.cursor;
    Check(page.records.size() == 1 && page.records[0].node_name == "sensor.2", "new node not followed");
    Check(page.nodes == std::vector<std::string>{"sensor.2"}, "dotted node discovery wrong");
    auto filtered = q;filtered.node = "worker";
    bool denied = false;
    try { ReadLogUpdates(filtered, cursor); } catch (const std::exception &) { denied = true; }
    Check(denied, "cursor reused with a different scope");
    filtered.min_level = "warn";filtered.text = "wanted";
    auto filter_cursor = ReadLogUpdates(filtered).cursor;
    row.node_name = "worker";row.sequence = 12;row.message = "wanted info";append(row, file);
    row.sequence = 13;row.level = "warn";row.message = "unwanted";append(row, file);
    row.sequence = 14;row.message = "wanted warning";append(row, file);
    auto matches = ReadLogUpdates(filtered, filter_cursor);
    Check(matches.records.size() == 2 && matches.records[0].sequence == 14 && matches.records[1].sequence == 13, "combined follow filters differ from history");
    page = ReadLogUpdates(q, cursor);cursor = page.cursor;
    while (page.has_more) { page = ReadLogUpdates(q, cursor);cursor = page.cursor; }
    { std::ofstream out(file, std::ios::trunc); }
    row.sequence = 15;append(row, file);
    page = ReadLogUpdates(q, cursor);cursor = page.cursor;
    Check(page.partial && page.records.size() == 1 && page.records[0].sequence == 15, "truncation must report discontinuity and restart");
    std::filesystem::remove(folder / "worker.1.jsonl");
    page = ReadLogUpdates(q, cursor);
    Check(page.partial, "removed tracked inode must report discontinuity");
    for (const auto &bad : {std::string("../bad"), std::string(32770, '0'), std::string("5b5d")}) {
      denied = false;try { ReadLogUpdates(q, bad); } catch (...) { denied = true; }
      Check(denied, "malformed update cursor accepted");
    }
    run.Finish(0, "done", 0);
    std::filesystem::remove_all(dir);
    std::cout << "log updates: partial lines, old timestamps, bounded backlog, idle reads, rotation, nodes, filters, truncation and cursor scope passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::filesystem::remove_all(dir);std::cerr << e.what() << '\n';return 1;
  }
}
