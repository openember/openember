// Copyright (c) 2026, OpenEmber Team. SPDX-License-Identifier: Apache-2.0
#pragma once
#include "openember/logging/logger.hpp"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace openember::logging {
// Local storage/query API. No daemon or product-specific paths are required.
struct JournalOptions {
  std::string directory, robot_id, node_name, connect, run_id, boot_id;
  std::size_t max_runs = 20, max_total_bytes = 256 * 1024 * 1024;
  std::string level = "info";
  std::size_t file_bytes = 2 * 1024 * 1024, backups = 3, queue_capacity = 2048;
};
struct Record {
  std::uint64_t ts_ms = 0, sequence = 0;
  std::uint32_t pid = 0;
  std::string robot_id, node_name, instance, logger, level, message, run_id,
      boot_id;
  bool truncated = false;
};
struct JournalStatus {
  std::uint64_t queued = 0, dropped = 0, write_errors = 0, publish_errors = 0;
  std::string last_error;
};
struct LogQuery {
  std::string directory, robot_id, node, min_level, text, before, run_id;
  std::uint64_t since_ms = 0, until_ms = 0;
  std::size_t limit = 100, scan_bytes = 16 * 1024 * 1024;
  std::uint32_t budget_ms = 300;
};
struct LogPage {
  std::vector<Record> records;
  std::string next_cursor, error;
  bool available = false, partial = false;
  std::size_t scanned_bytes = 0, invalid_records = 0;
};
// A stateless file-position cursor, independent of record timestamps. An empty
// cursor captures complete-line file ends without returning existing records;
// obtain it before QueryLogs, then merge subsequent updates by record identity.
struct LogUpdates {
  std::vector<Record> records;
  std::vector<std::string> nodes;
  std::string cursor, error;
  bool available = false, partial = false, has_more = false;
  std::size_t invalid_records = 0, scanned_bytes = 0;
};
LogUpdates ReadLogUpdates(const LogQuery &, const std::string &cursor = {});
struct RunInfo {
  std::string run_id, boot_id, robot_id, launch_file, version, state,
      exit_reason;
  std::uint64_t ordinal = 0, started_ms = 0, ended_ms = 0,
                manager_start_ticks = 0, node_failures = 0, bytes = 0;
  std::uint32_t manager_pid = 0;
  int exit_code = -1;
};
struct RunList {
  std::vector<RunInfo> runs;
  bool partial = false;
};
std::string NewRunId();
std::string HostBootId();
std::string StandaloneRunId();
std::string RunJson(const RunInfo &);
RunList ListRuns(const std::string &directory, const std::string &robot);
// Acquires a process-lifetime retention lease and an exclusive manager lease.
// Finish is explicit: destruction alone never claims a clean termination.
class RunRecorder {
public:
  RunRecorder(const JournalOptions &, const std::string &launch_file,
              const std::string &version);
  ~RunRecorder();
  RunRecorder(const RunRecorder &) = delete;
  RunRecorder &operator=(const RunRecorder &) = delete;
  void UpdateNodeFailures(std::uint64_t node_failures);
  void Finish(int exit_code, const std::string &reason,
              std::uint64_t node_failures);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
void PruneRuns(const JournalOptions &);
struct RunArchive {
  std::string path; // Private temporary tar file; caller unlinks after use.
  std::uint64_t bytes = 0;
};
// Streams retained files, not the capped interactive query. Rejects oversized
// archives and traversal; preserves a snapshot of files opened for this export.
RunArchive ExportRun(const std::string &directory, const std::string &robot,
                     const std::string &run_id,
                     std::size_t max_bytes = 512 * 1024 * 1024,
                     std::uint32_t budget_ms = 15000,
                     const std::function<bool()> &cancelled = {});
bool JournalEnabled();
JournalOptions
JournalEnvironment(const std::string &fallback_node = "openember");
void ValidateJournalOptions(const JournalOptions &);
bool ManagedWrite(Level, const std::string &logger, std::string_view tag,
                  std::string_view message, std::string_view threshold = {});
JournalStatus ManagedStatus();
// A bounded wait for pending writes; this is not fsync or a delivery guarantee.
bool FlushManaged(std::uint32_t timeout_ms = 2000);
std::string RecordJson(const Record &);
Record ParseRecord(const std::string &);
LogPage QueryLogs(const LogQuery &);
} // namespace openember::logging
