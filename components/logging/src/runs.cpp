// Copyright (c) 2026, OpenEmber Team. SPDX-License-Identifier: Apache-2.0
#include "openember/logging/journal.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <sstream>
#include <stdexcept>
#include <sys/file.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <tuple>
#include <unistd.h>
namespace openember::logging {
namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
struct Fd {
  int n = -1;
  explicit Fd(int v = -1) : n(v) {}
  ~Fd() {
    if (n >= 0)
      close(n);
  }
  Fd(const Fd &) = delete;
  Fd &operator=(const Fd &) = delete;
};
bool Id(const std::string &s) {
  return !s.empty() && s.size() <= 128 && s != "." && s != ".." &&
         s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVW"
                             "XYZ0123456789_.-") == std::string::npos;
}
std::uint64_t Now() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}
void Owned(int fd, bool directory = false) {
  struct stat st {};
  if (fd < 0 || fstat(fd, &st) || st.st_uid != geteuid() ||
      (directory ? !S_ISDIR(st.st_mode)
                 : (!S_ISREG(st.st_mode) || st.st_nlink != 1)))
    throw std::runtime_error(
        "run storage is not an owned regular file/directory");
}
int Root(const std::string &directory, const std::string &robot, bool create) {
  if (!Id(robot) || !std::filesystem::path(directory).is_absolute())
    throw std::invalid_argument("invalid run storage path");
  const auto path = std::filesystem::path(directory) / robot;
  if (create)
    std::filesystem::create_directories(path);
  Fd fd(open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
  Owned(fd.n, true);
  if (create && fchmod(fd.n, 0700))
    throw std::runtime_error("cannot protect run directory");
  const int result = fd.n;
  fd.n = -1;
  return result;
}
int Dir(int root, const std::string &run, bool create) {
  if (!Id(run))
    throw std::invalid_argument("invalid run ID");
  if (create && mkdirat(root, run.c_str(), 0700) && errno != EEXIST)
    throw std::runtime_error("cannot create run directory");
  Fd fd(openat(root, run.c_str(),
               O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
  Owned(fd.n, true);
  const int result = fd.n;
  fd.n = -1;
  return result;
}
int Lease(int root, const char *name, int operation) {
  Fd fd(openat(root, name, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600));
  Owned(fd.n);
  if (flock(fd.n, operation | LOCK_NB))
    throw std::runtime_error("run is in use");
  const int result = fd.n;
  fd.n = -1;
  return result;
}
void Write(int fd, const char *data, std::size_t size) {
  while (size) {
    auto n = write(fd, data, size);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      throw std::runtime_error("run storage write failed");
    data += n;
    size -= n;
  }
}
std::string Read(int root, const std::string &name, std::size_t limit) {
  Fd fd(openat(root, name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
  Owned(fd.n);
  struct stat st {};
  fstat(fd.n, &st);
  if (st.st_size < 0 || std::uint64_t(st.st_size) > limit)
    throw std::runtime_error("run metadata exceeds limit");
  std::string bytes(st.st_size, '\0');
  std::size_t got = 0;
  while (got < bytes.size()) {
    auto n = read(fd.n, bytes.data() + got, bytes.size() - got);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      throw std::runtime_error("incomplete run metadata");
    got += n;
  }
  return bytes;
}
std::uint64_t ProcessTicks(std::uint32_t pid) {
  std::ifstream file("/proc/" + std::to_string(pid) + "/stat");
  std::string line;
  std::getline(file, line);
  const auto end = line.rfind(')');
  if (end == std::string::npos)
    return 0;
  std::istringstream values(line.substr(end + 2));
  std::string value;
  for (int field = 3; field <= 22; ++field) {
    if (!(values >> value))
      return 0;
    if (field == 3 && (value == "Z" || value == "X"))
      return 0;
  }
  try {
    return std::stoull(value);
  } catch (...) {
    return 0;
  }
}
RunInfo Parse(const std::string &bytes) {
  const auto j = Json::parse(bytes);
  RunInfo r;
  if (j.at("schema_version") != 1)
    throw std::runtime_error("unknown run metadata schema");
  r.run_id = j.at("run_id");
  r.boot_id = j.at("boot_id");
  r.robot_id = j.at("robot_id");
  r.launch_file = j.at("launch_file");
  r.version = j.at("version");
  r.state = j.at("state");
  r.ordinal = j.at("ordinal");
  r.exit_reason = j.value("exit_reason", "");
  r.started_ms = j.at("started_ms");
  r.ended_ms = j.value("ended_ms", 0ULL);
  r.manager_pid = j.at("manager_pid");
  r.manager_start_ticks = j.at("manager_start_ticks");
  r.exit_code = j.value("exit_code", -1);
  r.node_failures = j.value("node_failures", 0ULL);
  if (!Id(r.run_id) || !Id(r.boot_id) || !Id(r.robot_id) || !r.ordinal ||
      !r.started_ms || !r.manager_pid || !r.manager_start_ticks ||
      r.launch_file.size() > 4096 || r.version.size() > 128 ||
      r.exit_reason.size() > 1024 ||
      (r.state != "running" && r.state != "stopped" && r.state != "failed"))
    throw std::runtime_error("invalid run metadata");
  if (r.state == "running" &&
      (r.boot_id != HostBootId() ||
       ProcessTicks(r.manager_pid) != r.manager_start_ticks))
    r.state = "unconfirmed";
  return r;
}
void Save(int root, const RunInfo &r) {
  const auto tmp = ".run-" + std::to_string(getpid()) + ".tmp";
  Fd fd(openat(root, tmp.c_str(),
               O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600));
  Owned(fd.n);
  try {
    const auto bytes = RunJson(r) + "\n";
    Write(fd.n, bytes.data(), bytes.size());
    if (renameat(root, tmp.c_str(), root, "run.json"))
      throw std::runtime_error("cannot commit run metadata");
  } catch (...) {
    unlinkat(root, tmp.c_str(), 0);
    throw;
  }
}
std::vector<std::string> Names(int root, bool &partial) {
  Fd copy(openat(root, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  DIR *dir = fdopendir(copy.n);
  if (!dir)
    throw std::runtime_error("cannot enumerate run directory");
  copy.n = -1;
  std::vector<std::string> names;
  std::size_t count = 0;
  while (auto *e = readdir(dir)) {
    if (++count > 4096) {
      partial = true;
      break;
    }
    std::string name = e->d_name;
    if (Id(name))
      names.push_back(std::move(name));
  }
  closedir(dir);
  return names;
}
std::uint64_t Bytes(int root) {
  bool partial = false;
  std::uint64_t size = 0;
  for (const auto &name : Names(root, partial)) {
    struct stat st {};
    if (!fstatat(root, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) &&
        S_ISREG(st.st_mode))
      size += st.st_size;
  }
  if (partial)
    throw std::runtime_error("too many run files");
  return size;
}
std::uint64_t NextOrdinal(int root) {
  Fd lease(Lease(root, "runs.lock", LOCK_EX));
  std::uint64_t value = 0;
  struct stat st {};
  if (!fstatat(root, "runs.sequence", &st, AT_SYMLINK_NOFOLLOW)) {
    const auto encoded = Read(root, "runs.sequence", 64);
    const auto j = Json::parse(encoded);
    if (!j.is_number_unsigned())
      throw std::runtime_error("invalid run sequence");
    value = j.get<std::uint64_t>();
  }
  if (value == UINT64_MAX)
    throw std::runtime_error("run sequence exhausted");
  const auto tmp = ".sequence-" + std::to_string(getpid()) + ".tmp";
  Fd file(openat(root, tmp.c_str(),
                 O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600));
  Owned(file.n);
  try {
    const auto encoded = std::to_string(++value);
    Write(file.n, encoded.data(), encoded.size());
    if (renameat(root, tmp.c_str(), root, "runs.sequence"))
      throw std::runtime_error("cannot update run sequence");
  } catch (...) {
    unlinkat(root, tmp.c_str(), 0);
    throw;
  }
  return value;
}
} // namespace
std::string NewRunId() {
  std::array<unsigned char, 16> bytes{};
  std::size_t got = 0;
  while (got < bytes.size()) {
    auto n = getrandom(bytes.data() + got, bytes.size() - got, 0);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      throw std::runtime_error("cannot generate run ID");
    got += n;
  }
  std::string id = "run-";
  for (auto c : bytes) {
    id += "0123456789abcdef"[c >> 4];
    id += "0123456789abcdef"[c & 15];
  }
  return id;
}
std::string HostBootId() {
  static const auto boot = [] {
    std::ifstream file("/proc/sys/kernel/random/boot_id");
    std::string id;
    std::getline(file, id);
    if (!Id(id))
      throw std::runtime_error("cannot read host boot ID");
    return id;
  }();
  return boot;
}
std::string StandaloneRunId() {
  static const auto id = NewRunId();
  return id;
}
std::string RunJson(const RunInfo &r) {
  return Json{{"schema_version", 1},
              {"run_id", r.run_id},
              {"boot_id", r.boot_id},
              {"robot_id", r.robot_id},
              {"ordinal", r.ordinal},
              {"launch_file", r.launch_file},
              {"version", r.version},
              {"state", r.state},
              {"started_ms", r.started_ms},
              {"ended_ms", r.ended_ms},
              {"manager_pid", r.manager_pid},
              {"manager_start_ticks", r.manager_start_ticks},
              {"exit_code", r.exit_code},
              {"exit_reason", r.exit_reason},
              {"node_failures", r.node_failures},
              {"bytes", r.bytes}}
      .dump();
}
struct RunRecorder::Impl {
  JournalOptions options;
  RunInfo info;
  Fd root, lease, manager;
  Impl(const JournalOptions &o, const std::string &launch,
       const std::string &version)
      : options(o) {
    ValidateJournalOptions(o);
    Fd parent(Root(o.directory, o.robot_id, true));
    root.n = Dir(parent.n, o.run_id, true);
    lease.n = Lease(root.n, "retain.lock", LOCK_SH);
    manager.n = Lease(root.n, "manager.lock", LOCK_EX);
    struct stat st {};
    if (!fstatat(root.n, "run.json", &st, AT_SYMLINK_NOFOLLOW))
      throw std::runtime_error("run ID already exists");
    info.run_id = o.run_id;
    info.boot_id = o.boot_id;
    info.robot_id = o.robot_id;
    info.launch_file = launch;
    info.ordinal = NextOrdinal(parent.n);
    info.version = version;
    info.state = "running";
    info.started_ms = Now();
    info.manager_pid = getpid();
    info.manager_start_ticks = ProcessTicks(getpid());
    Save(root.n, info);
  }
};
RunRecorder::RunRecorder(const JournalOptions &o, const std::string &launch,
                         const std::string &version)
    : impl_(std::make_unique<Impl>(o, launch, version)) {
  PruneRuns(o);
}
RunRecorder::~RunRecorder() = default;
void RunRecorder::UpdateNodeFailures(std::uint64_t failures) {
  impl_->info.node_failures = failures;
  Save(impl_->root.n, impl_->info);
}
void RunRecorder::Finish(int code, const std::string &reason,
                         std::uint64_t failures) {
  auto &r = impl_->info;
  r.ended_ms = Now();
  r.exit_code = code;
  r.exit_reason = reason.substr(0, 1024);
  r.node_failures = failures;
  r.state = code ? "failed" : "stopped";
  Save(impl_->root.n, r);
}
RunList ListRuns(const std::string &directory, const std::string &robot) {
  RunList result;
  Fd root(Root(directory, robot, false));
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
  for (const auto &name : Names(root.n, result.partial)) {
    if (std::chrono::steady_clock::now() > deadline) {
      result.partial = true;
      break;
    }
    struct stat st {};
    if (fstatat(root.n, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) ||
        !S_ISDIR(st.st_mode))
      continue;
    if (result.runs.size() >= 512) {
      result.partial = true;
      break;
    }
    try {
      Fd dir(Dir(root.n, name, false));
      auto info = Parse(Read(dir.n, "run.json", 16384));
      if (info.run_id != name || info.robot_id != robot)
        throw std::runtime_error("run identity mismatch");
      info.bytes = Bytes(dir.n);
      result.runs.push_back(std::move(info));
    } catch (...) {
      result.partial = true;
    }
  }
  std::sort(
      result.runs.begin(), result.runs.end(), [](const auto &a, const auto &b) {
        return std::tie(a.ordinal, a.run_id) > std::tie(b.ordinal, b.run_id);
      });
  return result;
}
void PruneRuns(const JournalOptions &o) {
  const auto list = ListRuns(o.directory, o.robot_id);
  std::uint64_t total = 0;
  std::size_t count = list.runs.size();
  for (const auto &r : list.runs)
    total += r.bytes;
  Fd root(Root(o.directory, o.robot_id, false));
  for (auto it = list.runs.rbegin(); it != list.runs.rend(); ++it) {
    if (count <= o.max_runs && total <= o.max_total_bytes)
      break;
    if (it->run_id == o.run_id || it->state == "running")
      continue;
    try {
      Fd dir(Dir(root.n, it->run_id, false));
      Fd lease(Lease(dir.n, "retain.lock", LOCK_EX));
      std::filesystem::remove_all(std::filesystem::path(o.directory) /
                                  o.robot_id / it->run_id);
      --count;
      total -= it->bytes;
    } catch (...) { /* Active writers/exporters or filesystem failures keep
                       their data. */
    }
  }
}
namespace {
void TarHeader(int fd, const std::string &name, std::uint64_t size,
               char type = '0') {
  if (name.size() > 100) {
    TarHeader(fd, "././@LongLink", name.size() + 1, 'L');
    Write(fd, name.c_str(), name.size() + 1);
    const std::string padding((512 - (name.size() + 1) % 512) % 512, '\0');
    Write(fd, padding.data(), padding.size());
  }
  std::array<char, 512> h{};
  std::memcpy(h.data(), name.data(), std::min<std::size_t>(100, name.size()));
  std::snprintf(h.data() + 100, 8, "%07o", 0600);
  std::snprintf(h.data() + 108, 8, "%07o", 0);
  std::snprintf(h.data() + 116, 8, "%07o", 0);
  std::snprintf(h.data() + 124, 12, "%011llo", (unsigned long long)size);
  std::snprintf(h.data() + 136, 12, "%011llo",
                (unsigned long long)(Now() / 1000));
  std::memset(h.data() + 148, ' ', 8);
  h[156] = type;
  std::memcpy(h.data() + 257, "ustar", 5);
  h[263] = '0';
  h[264] = '0';
  unsigned sum = 0;
  for (unsigned char c : h)
    sum += c;
  std::snprintf(h.data() + 148, 7, "%06o", sum);
  h[155] = ' ';
  Write(fd, h.data(), h.size());
}
void TarString(int fd, const std::string &name, const std::string &bytes) {
  TarHeader(fd, name, bytes.size());
  Write(fd, bytes.data(), bytes.size());
  const std::string padding((512 - bytes.size() % 512) % 512, '\0');
  Write(fd, padding.data(), padding.size());
}
} // namespace
RunArchive ExportRun(const std::string &directory, const std::string &robot,
                     const std::string &run, std::size_t max_bytes,
                     std::uint32_t budget_ms,
                     const std::function<bool()> &cancelled) {
  if (!Id(run) || max_bytes < 1024 || max_bytes > 1024ULL * 1024 * 1024 ||
      budget_ms < 1 || budget_ms > 30000)
    throw std::invalid_argument("invalid run export request");
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(budget_ms);
  Fd root(Root(directory, robot, false)), dir(Dir(root.n, run, false));
  Fd lease(Lease(dir.n, "retain.lock", LOCK_SH));
  auto info = Parse(Read(dir.n, "run.json", 16384));
  if (info.robot_id != robot || info.run_id != run)
    throw std::runtime_error("run identity mismatch");
  struct File {
    std::string name;
    std::unique_ptr<Fd> fd;
    std::uint64_t size;
  };
  std::vector<File> files;
  std::uint64_t total = 0;
  bool partial = false;
  auto names = Names(dir.n, partial);
  std::sort(names.begin(), names.end());
  if (partial)
    throw std::runtime_error("run has too many files to export");
  for (const auto &name : names) {
    if (cancelled && cancelled())
      throw std::runtime_error("run export cancelled");
    if (name.size() < 7 || name.substr(name.size() - 6) != ".jsonl")
      continue;
    auto fd = std::make_unique<Fd>(
        openat(dir.n, name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    Owned(fd->n);
    struct stat st {};
    if (fstat(fd->n, &st) || st.st_size < 0)
      throw std::runtime_error("cannot inspect run log");
    total += st.st_size;
    if (total > max_bytes || files.size() >= 512)
      throw std::runtime_error("run exceeds export size/file limit");
    files.push_back({name, std::move(fd), std::uint64_t(st.st_size)});
  }
  char temp[] = "/tmp/openember-run-export-XXXXXX";
  Fd output(mkstemp(temp));
  if (output.n < 0)
    throw std::runtime_error("cannot create private export file");
  fcntl(output.n, F_SETFD, FD_CLOEXEC);
  try {
    Json manifest = {
        {"schema_version", 1},
        {"run_id", run},
        {"exported_ms", Now()},
        {"scope", "retained-files-snapshot"},
        {"complete_run_guaranteed", false},
        {"run_was_active", info.state == "running"},
        {"files", Json::array()},
        {"note", "Includes retained API logs only. Rotation, queue drops and "
                 "interrupted writes may leave gaps."}};
    for (auto &file : files) {
      if (cancelled && cancelled())
        throw std::runtime_error("run export cancelled");
      // Exclude an in-progress trailing record from a live file snapshot.
      auto size = file.size;
      std::array<char, 65536> buffer{};
      if (size) {
        const auto tail = std::min<std::uint64_t>(size, buffer.size());
        const auto n = pread(file.fd->n, buffer.data(), tail, size - tail);
        if (n != static_cast<ssize_t>(tail))
          throw std::runtime_error("log changed during export; retry");
        const auto last = std::string_view(buffer.data(), tail).rfind('\n');
        size = last == std::string_view::npos ? size - tail
                                              : size - tail + last + 1;
      }
      TarHeader(output.n, file.name, size);
      std::uint64_t got = 0;
      while (got < size) {
        if (cancelled && cancelled())
          throw std::runtime_error("run export cancelled");
        if ((cancelled && cancelled()) ||
            std::chrono::steady_clock::now() > deadline)
          throw std::runtime_error("run export time limit reached");
        const auto count = std::min<std::uint64_t>(buffer.size(), size - got);
        const auto n = pread(file.fd->n, buffer.data(), count, got);
        if (n < 0 && errno == EINTR)
          continue;
        if (n <= 0)
          throw std::runtime_error("log changed during export; retry");
        Write(output.n, buffer.data(), n);
        got += n;
      }
      const std::string padding((512 - size % 512) % 512, '\0');
      Write(output.n, padding.data(), padding.size());
      manifest["files"].push_back(
          {{"name", file.name},
           {"bytes", size},
           {"trailing_bytes_omitted", file.size - size}});
    }
    TarString(output.n, "run.json", RunJson(info) + "\n");
    TarString(output.n, "export.json", manifest.dump(2) + "\n");
    std::array<char, 1024> end{};
    Write(output.n, end.data(), end.size());
    struct stat st {};
    fstat(output.n, &st);
    return {temp, std::uint64_t(st.st_size)};
  } catch (...) {
    unlink(temp);
    throw;
  }
}
} // namespace openember::logging
