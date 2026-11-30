// Copyright (c) 2026, OpenEmber Team. SPDX-License-Identifier: Apache-2.0
#include "openember/logging/journal.hpp"
#include "openember/msgs/log/v1/log.pb.h"
#include "openember/transport/publisher.hpp"
#include "openember/transport/session.hpp"
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <set>
#include <stdexcept>
#include <sys/file.h>
#include <sys/stat.h>
#include <thread>
#include <tuple>
#include <unistd.h>

namespace openember::logging {
namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
constexpr std::size_t kMessageBytes = 4096, kLineBytes = 32768;
std::uint64_t Now() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}
bool Id(const std::string &s) {
  return !s.empty() && s.size() <= 128 && s != "." && s != ".." &&
         s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVW"
                             "XYZ0123456789_-.") == std::string::npos;
}
int Rank(const std::string &s) {
  if (s == "debug")
    return 10;
  if (s == "info")
    return 20;
  if (s == "warn" || s == "warning")
    return 30;
  if (s == "error")
    return 40;
  return 0;
}
std::string Env(const char *key, std::string fallback = {}) {
  const char *p = std::getenv(key);
  return p ? p : std::move(fallback);
}
std::size_t Number(const char *key, std::size_t fallback) {
  auto s = Env(key);
  if (s.empty())
    return fallback;
  if (s.size() > 10 || s.find_first_not_of("0123456789") != std::string::npos)
    throw std::invalid_argument(std::string("invalid logging option ") + key);
  return std::stoull(s);
}
std::string Clip(std::string_view s, bool &clipped) {
  auto n = std::min(s.size(), kMessageBytes);
  if (n < s.size()) {
    clipped = true;
    while (n && (static_cast<unsigned char>(s[n]) & 0xc0) == 0x80)
      --n;
  }
  return std::string(s.substr(0, n));
}
struct Fd {
  int value = -1;
  explicit Fd(int f = -1) : value(f) {}
  ~Fd() {
    if (value >= 0)
      close(value);
  }
  Fd(const Fd &) = delete;
  Fd &operator=(const Fd &) = delete;
};
int Root(const std::string &directory, const std::string &robot, bool create,
         const std::string &run = {}) {
  if (!Id(robot) || directory.empty() ||
      !std::filesystem::path(directory).is_absolute())
    throw std::invalid_argument(
        "logging requires an absolute directory and valid robot ID");
  auto path = std::filesystem::path(directory) / robot;
  if (!run.empty()) {
    if (!Id(run))
      throw std::invalid_argument("invalid run ID");
    Fd parent(Root(directory, robot, create));
    if (parent.value < 0)
      return -1;
    if (create && mkdirat(parent.value, run.c_str(), 0700) && errno != EEXIST)
      return -1;
    return openat(parent.value, run.c_str(),
                  O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  }
  if (create)
    std::filesystem::create_directories(path);
  const auto fd =
      open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  if (create && fd >= 0 && fchmod(fd, 0700)) {
    close(fd);
    return -1;
  }
  return fd;
}
void Regular(int fd) {
  struct stat s {};
  if (fd < 0 || fstat(fd, &s) || !S_ISREG(s.st_mode) || s.st_nlink != 1 ||
      s.st_uid != geteuid())
    throw std::runtime_error("log file is not an owned regular file");
}
using Key = std::tuple<std::uint64_t, std::string, std::string, std::uint64_t>;
Key SortKey(const Record &r) {
  return {r.ts_ms, r.node_name, r.instance, r.sequence};
}
std::string Cursor(const Record &r) {
  auto bytes =
      Json::array({r.ts_ms, r.node_name, r.instance, r.sequence}).dump();
  std::string out;
  for (unsigned char c : bytes) {
    out += "0123456789abcdef"[c >> 4];
    out += "0123456789abcdef"[c & 15];
  }
  return out;
}
Key DecodeCursor(const std::string &s) {
  if (s.size() > 1024 || s.size() % 2 ||
      s.find_first_not_of("0123456789abcdef") != std::string::npos)
    throw std::invalid_argument("invalid log cursor");
  auto nibble = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
  std::string bytes;
  for (std::size_t i = 0; i < s.size(); i += 2)
    bytes += char((nibble(s[i]) << 4) | nibble(s[i + 1]));
  auto j = Json::parse(bytes);
  if (!j.is_array() || j.size() != 4 || !j[0].is_number_unsigned() ||
      !j[3].is_number_unsigned() || !j[1].is_string() || !j[2].is_string() ||
      !Id(j[1]) || !Id(j[2]))
    throw std::invalid_argument("invalid log cursor");
  return {j[0].get<std::uint64_t>(), j[1].get<std::string>(),
          j[2].get<std::string>(), j[3].get<std::uint64_t>()};
}
struct Writer {
  int root = -1, lock = -1, file = -1;
  std::string stem;
  std::size_t bytes = 0;
  Writer(int dir, std::string name) : root(dir), stem(std::move(name)) {
    lock = openat(root, (stem + ".lock").c_str(),
                  O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
    try {
      Regular(lock);
      if (flock(lock, LOCK_EX | LOCK_NB))
        throw std::runtime_error(
            "log node file is already owned by another process");
      Open();
    } catch (...) {
      if (lock >= 0)
        close(lock);
      lock = -1;
      throw;
    }
  }
  ~Writer() {
    if (file >= 0)
      close(file);
    if (lock >= 0)
      close(lock);
  }
  void Open() {
    file = openat(root, (stem + ".jsonl").c_str(),
                  O_CREAT | O_WRONLY | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0600);
    try {
      Regular(file);
      fchmod(file, 0600);
      struct stat s {};
      fstat(file, &s);
      bytes = s.st_size;
    } catch (...) {
      if (file >= 0)
        close(file);
      file = -1;
      throw;
    }
  }
  void Write(const std::string &line, const JournalOptions &o) {
    if (file < 0)
      Open();
    if (bytes && bytes + line.size() > o.file_bytes) {
      close(file);
      file = -1;
      for (std::size_t n = o.backups; n > 0; --n) {
        auto from =
            stem + (n == 1 ? "" : "." + std::to_string(n - 1)) + ".jsonl";
        auto to = stem + "." + std::to_string(n) + ".jsonl";
        if (renameat(root, from.c_str(), root, to.c_str()) && errno != ENOENT)
          throw std::runtime_error("log rotation failed");
      }
      Open();
    }
    std::size_t written = 0;
    while (written < line.size()) {
      auto n = write(file, line.data() + written, line.size() - written);
      if (n < 0 && errno == EINTR)
        continue;
      if (n <= 0) {
        close(file);
        file = -1;
        throw std::runtime_error("log write failed");
      }
      written += n;
      bytes += n;
    }
  }
};
class Channel {
public:
  explicit Channel(JournalOptions o)
      : options(std::move(o)), instance("log-" + NewRunId().substr(4)) {
    ValidateJournalOptions(options);
    if (Env("OPENEMBER_LOG_RUN").empty()) {
      try {
        standalone = std::make_unique<RunRecorder>(
            options, "standalone:" + options.node_name, "");
      } catch (const std::exception &e) {
        ++write_errors;
        Error(e.what());
      }
    }
    worker = std::thread([this] { Run(); });
  }
  ~Channel() {
    {
      std::lock_guard<std::mutex> l(mutex);
      stopping = true;
    }
    changed.notify_all();
    worker.join();
    if (retention_lock >= 0)
      close(retention_lock);
  }
  bool Push(Record r, bool explicit_level = false) {
    r.sequence = ++sequence;
    r.robot_id = options.robot_id;
    r.run_id = options.run_id;
    r.boot_id = options.boot_id;
    if (r.node_name.empty())
      r.node_name = options.node_name;
    if (r.instance.empty())
      r.instance = instance;
    if (!r.pid)
      r.pid = getpid();
    if (!r.ts_ms)
      r.ts_ms = Now();
    r.message = Clip(r.message, r.truncated);
    if (!explicit_level && Rank(r.level) < Rank(options.level))
      return true;
    std::unique_lock<std::mutex> l(mutex, std::try_to_lock);
    if (!l.owns_lock() || stopping || queue.size() >= options.queue_capacity) {
      ++dropped;
      return false;
    }
    queue.push_back(std::move(r));
    changed.notify_one();
    return true;
  }
  JournalStatus Status() {
    std::lock_guard<std::mutex> l(mutex);
    return {queue.size(), dropped.load(), write_errors.load(),
            publish_errors.load(), last_error};
  }
  bool Flush(std::uint32_t ms) {
    std::unique_lock<std::mutex> l(mutex);
    return drained.wait_for(l, std::chrono::milliseconds(ms),
                            [&] { return queue.empty() && !active; });
  }

private:
  void Error(const std::string &message) {
    {
      std::lock_guard<std::mutex> l(mutex);
      last_error = message;
    }
    const auto now = Clock::now();
    if (last_report.time_since_epoch().count() == 0 ||
        now - last_report >= std::chrono::seconds(5)) {
      std::fprintf(stderr,
                   "[openember.logging] node=%s %s; writes=%llu publish=%llu "
                   "dropped=%llu\n",
                   options.node_name.c_str(), message.c_str(),
                   (unsigned long long)write_errors.load(),
                   (unsigned long long)publish_errors.load(),
                   (unsigned long long)dropped.load());
      last_report = now;
    }
  }
  void Publish(const Record &r) {
    if (options.connect.empty())
      return;
    if (!publisher) {
      auto now = Clock::now();
      if (now < retry) {
        ++publish_errors;
        return;
      }
      retry = now + std::chrono::seconds(2);
      transport::SessionOptions o;
      o.mode = transport::ZenohMode::kClient;
      o.robot_id = options.robot_id;
      o.connect = options.connect;
      session = std::make_unique<transport::Session>(o);
      if (!session->Open().Ok()) {
        ++publish_errors;
        session.reset();
        Error("log topic connection unavailable");
        return;
      }
      transport::TopicOptions topic;
      topic.name = "/openember/log";
      auto result = session->CreatePublisher(topic);
      if (!result.Ok()) {
        ++publish_errors;
        session.reset();
        Error("log topic publisher unavailable");
        return;
      }
      publisher =
          std::make_unique<transport::Publisher>(std::move(result.Value()));
    }
    openember::msgs::log::v1::LogRecord message;
    auto *h = message.mutable_header();
    h->set_robot_id(r.robot_id);
    h->set_source_node(r.node_name);
    h->set_source_instance(r.instance);
    h->set_sequence(r.sequence);
    h->set_timestamp_unix_ns(r.ts_ms * 1000000);
    message.set_node_name(r.node_name);
    message.set_logger_name(r.logger);
    message.set_message(r.message);
    namespace p = openember::msgs::log::v1;
    message.set_level(r.level == "debug"  ? p::LOG_LEVEL_DEBUG
                      : r.level == "info" ? p::LOG_LEVEL_INFO
                      : r.level == "warn" ? p::LOG_LEVEL_WARNING
                                          : p::LOG_LEVEL_ERROR);
    for (const auto &kv : std::map<std::string, std::string>{
             {"pid", std::to_string(r.pid)},
             {"run_id", r.run_id},
             {"boot_id", r.boot_id},
             {"truncated", r.truncated ? "true" : "false"}}) {
      auto *f = message.add_fields();
      f->set_key(kv.first);
      f->set_value(kv.second);
    }
    auto bytes = message.SerializeAsString();
    transport::ByteBuffer payload(bytes.begin(), bytes.end());
    if (!publisher->Publish(payload).Ok()) {
      ++publish_errors;
      publisher.reset();
      session.reset();
      Error("log topic publish failed; records remain in local files");
    }
  }
  void Run() {
    int root = -1;
    std::map<std::string, std::unique_ptr<Writer>> writers;
    for (;;) {
      Record r;
      {
        std::unique_lock<std::mutex> l(mutex);
        changed.wait(l, [&] { return stopping || !queue.empty(); });
        if (queue.empty() && stopping)
          break;
        r = std::move(queue.front());
        queue.pop_front();
        active = true;
      }
      try {
        if (root < 0) {
          root =
              Root(options.directory, options.robot_id, true, options.run_id);
          if (root < 0)
            throw std::runtime_error("log directory cannot be opened");
        }
        if (retention_lock < 0) {
          Fd lease(openat(root, "retain.lock",
                          O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600));
          Regular(lease.value);
          if (flock(lease.value, LOCK_SH | LOCK_NB))
            throw std::runtime_error("run is being pruned");
          retention_lock = lease.value;
          lease.value = -1;
        }
        const auto stem = r.node_name;
        if (!writers.count(stem)) {
          if (writers.size() >= 128)
            throw std::runtime_error("log writer limit reached");
          writers[stem] = std::make_unique<Writer>(root, stem);
        }
        writers.at(stem)->Write(RecordJson(r) + "\n", options);
      } catch (const std::exception &e) {
        ++write_errors;
        Error(e.what());
      }
      try {
        Publish(r);
      } catch (const std::exception &e) {
        ++publish_errors;
        publisher.reset();
        session.reset();
        Error(e.what());
      }
      if (dropped.load() != reported_dropped) {
        reported_dropped = dropped.load();
        Error("log queue full or busy; some records dropped");
      }
      {
        std::lock_guard<std::mutex> l(mutex);
        active = false;
        if (queue.empty())
          drained.notify_all();
      }
    }
    // Zenoh uses thread-local runtime state. Release its objects on the worker
    // that created them, before that thread exits. A static Channel destructor
    // runs after the main thread's Rust TLS cleanup and must only join here.
    publisher.reset();
    session.reset();
    writers.clear();
    if (root >= 0)
      close(root);
  }
  JournalOptions options;
  int retention_lock = -1;
  std::unique_ptr<RunRecorder> standalone;
  std::string instance, last_error;
  std::mutex mutex;
  std::condition_variable changed, drained;
  std::deque<Record> queue;
  bool stopping = false, active = false;
  std::thread worker;
  std::atomic<std::uint64_t> sequence{0}, dropped{0}, write_errors{0},
      publish_errors{0};
  std::uint64_t reported_dropped = 0;
  Clock::time_point last_report{}, retry{};
  std::unique_ptr<transport::Session> session;
  std::unique_ptr<transport::Publisher> publisher;
};
Channel &Shared() {
  static Channel channel(JournalEnvironment());
  return channel;
}
} // namespace

bool JournalEnabled() { return !Env("OPENEMBER_LOG_DIR").empty(); }
JournalOptions JournalEnvironment(const std::string &fallback) {
  JournalOptions o;
  o.directory = Env("OPENEMBER_LOG_DIR");
  o.robot_id = Env("OPENEMBER_LOG_ROBOT", "openember");
  o.node_name = Env("OPENEMBER_LOG_NODE", fallback);
  o.connect = Env("OPENEMBER_LOG_CONNECT");
  o.run_id = Env("OPENEMBER_LOG_RUN", StandaloneRunId());
  o.boot_id = HostBootId();
  o.max_runs = Number("OPENEMBER_LOG_MAX_RUNS", 20);
  o.max_total_bytes = Number("OPENEMBER_LOG_TOTAL_MB", 256) * 1024 * 1024;
  o.level = Env("OPENEMBER_LOG_LEVEL", "info");
  o.file_bytes = Number("OPENEMBER_LOG_ROTATE_MB", 2) * 1024 * 1024;
  o.backups = Number("OPENEMBER_LOG_BACKUPS", 3);
  o.queue_capacity = Number("OPENEMBER_LOG_QUEUE", 2048);
  ValidateJournalOptions(o);
  return o;
}
void ValidateJournalOptions(const JournalOptions &o) {
  if ((!o.run_id.empty() && !Id(o.run_id)) ||
      (!o.boot_id.empty() && !Id(o.boot_id)) || o.max_runs < 1 ||
      o.max_runs > 512 || o.max_total_bytes < 16 * 1024 * 1024 ||
      o.max_total_bytes > 4ULL * 1024 * 1024 * 1024 || !Id(o.robot_id) ||
      !Id(o.node_name) || o.directory.empty() ||
      !std::filesystem::path(o.directory).is_absolute() || !Rank(o.level) ||
      o.file_bytes < 1024 || o.file_bytes > 64 * 1024 * 1024 || o.backups < 1 ||
      o.backups > 16 || o.queue_capacity < 1 || o.queue_capacity > 8192)
    throw std::invalid_argument("invalid journal configuration");
  if (!o.connect.empty()) {
    const std::string prefix = "tcp/127.0.0.1:";
    auto port = o.connect.substr(std::min(prefix.size(), o.connect.size()));
    if (o.connect.rfind(prefix, 0) || port.empty() || port.size() > 5 ||
        port.find_first_not_of("0123456789") != std::string::npos ||
        std::stoul(port) < 1 || std::stoul(port) > 65535)
      throw std::invalid_argument(
          "journal topic requires a local loopback TCP router");
  }
}
bool ManagedWrite(Level level, const std::string &logger, std::string_view tag,
                  std::string_view message, std::string_view threshold) {
  Record r;
  r.logger = logger;
  r.level = level == Level::Debug  ? "debug"
            : level == Level::Info ? "info"
            : level == Level::Warn ? "warn"
                                   : "error";
  r.message = tag.empty()
                  ? std::string(message.substr(0, kMessageBytes + 4))
                  : "[" + std::string(tag.substr(0, 128)) + "] " +
                        std::string(message.substr(0, kMessageBytes + 4));
  r.truncated = message.size() > kMessageBytes;
  r.logger.resize(std::min<std::size_t>(r.logger.size(), 256));
  if (!threshold.empty() &&
      (threshold == "off" || Rank(r.level) < Rank(std::string(threshold))))
    return true;
  return Shared().Push(std::move(r), !threshold.empty());
}
JournalStatus ManagedStatus() {
  return JournalEnabled() ? Shared().Status() : JournalStatus{};
}
bool FlushManaged(std::uint32_t ms) {
  return !JournalEnabled() || Shared().Flush(std::min<std::uint32_t>(ms, 5000));
}
std::string RecordJson(const Record &r) {
  return Json{{"schema_version", 2},
              {"ts_ms", r.ts_ms},
              {"robot_id", r.robot_id},
              {"run_id", r.run_id},
              {"boot_id", r.boot_id},
              {"proc", r.node_name},
              {"source_instance", r.instance},
              {"sequence", r.sequence},
              {"pid", r.pid},
              {"logger_name", r.logger},
              {"lvl", r.level},
              {"msg", r.message},
              {"truncated", r.truncated}}
      .dump(-1, ' ', false, Json::error_handler_t::replace);
}
Record ParseRecord(const std::string &bytes) {
  if (bytes.size() > kLineBytes)
    throw std::invalid_argument("log record exceeds limit");
  const auto j = Json::parse(bytes);
  Record r;
  if (j.at("schema_version") != 2 || !j.at("ts_ms").is_number_unsigned() ||
      !j.at("sequence").is_number_unsigned() ||
      !j.at("pid").is_number_unsigned())
    throw std::invalid_argument("invalid log record schema");
  r.ts_ms = j.at("ts_ms").get<std::uint64_t>();
  r.sequence = j.at("sequence").get<std::uint64_t>();
  auto pid = j.at("pid").get<std::uint64_t>();
  if (!pid || pid > UINT32_MAX)
    throw std::invalid_argument("invalid log PID");
  r.pid = pid;
  r.robot_id = j.at("robot_id");
  r.run_id = j.at("run_id");
  r.boot_id = j.at("boot_id");
  r.node_name = j.at("proc");
  r.instance = j.at("source_instance");
  r.logger = j.at("logger_name");
  r.level = j.at("lvl");
  r.message = j.at("msg");
  r.truncated = j.value("truncated", false);
  if (!r.ts_ms || !r.sequence || !Id(r.robot_id) || !Id(r.node_name) ||
      !Id(r.instance) || !Id(r.run_id) || !Id(r.boot_id) ||
      r.logger.size() > 256 || !Rank(r.level) ||
      r.message.size() > kMessageBytes)
    throw std::invalid_argument("invalid log record fields");
  return r;
}
namespace {
bool NodeFile(const std::string &name, const std::string &node) {
  if (name == node + ".jsonl")
    return true;
  for (unsigned backup = 1; backup <= 16; ++backup)
    if (name == node + "." + std::to_string(backup) + ".jsonl")
      return true;
  return false;
}
} // namespace
LogPage QueryLogs(const LogQuery &q) {
  if (!Id(q.robot_id) || (!q.node.empty() && !Id(q.node)) ||
      (!q.run_id.empty() && !Id(q.run_id)) ||
      (!q.min_level.empty() && !Rank(q.min_level)) || q.text.size() > 256 ||
      q.limit < 1 || q.limit > 1000 || q.scan_bytes < 1024 ||
      q.scan_bytes > 32 * 1024 * 1024 || q.budget_ms < 1 ||
      q.budget_ms > 1000 || (q.until_ms && q.since_ms > q.until_ms))
    throw std::invalid_argument("invalid log query");
  const auto before = q.before.empty() ? Key{UINT64_MAX, "~", "~", UINT64_MAX}
                                       : DecodeCursor(q.before);
  LogPage page;
  Fd root(Root(q.directory, q.robot_id, false));
  if (root.value < 0) {
    page.error = "日志目录不可用，请检查日志存储配置。";
    return page;
  }
  page.available = true;
  struct File {
    std::string name, run;
    std::int64_t modified;
  };
  std::vector<File> files;
  std::vector<std::string> runs;
  if (!q.run_id.empty())
    runs.push_back(q.run_id);
  else {
    const auto list = ListRuns(q.directory, q.robot_id);
    page.partial = list.partial;
    for (const auto &r : list.runs)
      runs.push_back(r.run_id);
  }
  for (const auto &run : runs) {
    Fd run_root(Root(q.directory, q.robot_id, false, run));
    if (run_root.value < 0)
      continue;
    DIR *dir = fdopendir(dup(run_root.value));
    if (!dir) {
      page.partial = true;
      continue;
    }
    std::size_t entries = 0;
    while (auto *e = readdir(dir)) {
      if (++entries > 4096 || files.size() >= 256) {
        page.partial = true;
        break;
      }
      std::string name = e->d_name;
      if (name.size() < 7 || name.size() > 160 ||
          name.substr(name.size() - 6) != ".jsonl" ||
          name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRS"
                                 "TUVWXYZ0123456789_.-") != std::string::npos ||
          (!q.node.empty() && !NodeFile(name, q.node)))
        continue;
      struct stat st {};
      if (fstatat(run_root.value, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) ||
          !S_ISREG(st.st_mode))
        continue;
      files.push_back(
          {name, run, st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec});
    }
    closedir(dir);
    if (files.size() >= 256)
      break;
  }
  std::sort(files.begin(), files.end(), [](const auto &a, const auto &b) {
    return a.modified > b.modified;
  });
  std::map<Key, Record, std::greater<Key>> records;
  const auto deadline = Clock::now() + std::chrono::milliseconds(q.budget_ms);
  for (const auto &f : files) {
    if (page.scanned_bytes >= q.scan_bytes || Clock::now() > deadline) {
      page.partial = true;
      break;
    }
    Fd run_root(Root(q.directory, q.robot_id, false, f.run));
    if (run_root.value < 0) {
      page.partial = true;
      continue;
    }
    Fd file(openat(run_root.value, f.name.c_str(),
                   O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    try {
      Regular(file.value);
    } catch (...) {
      page.partial = true;
      continue;
    }
    struct stat st {};
    if (fstat(file.value, &st) || st.st_size <= 0)
      continue;
    const auto size = std::size_t(st.st_size),
               count = std::min({size, q.scan_bytes - page.scanned_bytes,
                                 std::size_t(4 * 1024 * 1024)});
    const auto offset = size - count;
    std::string bytes(count, '\0');
    std::size_t got = 0;
    while (got < count) {
      auto n = pread(file.value, bytes.data() + got, count - got, offset + got);
      if (n < 0 && errno == EINTR)
        continue;
      if (n <= 0)
        break;
      got += n;
    }
    bytes.resize(got);
    page.scanned_bytes += got;
    if (offset)
      page.partial = true;
    const auto first_newline = bytes.find('\n');
    std::size_t start =
        offset ? (first_newline == std::string::npos ? bytes.size()
                                                     : first_newline + 1)
               : 0;
    while (start < bytes.size()) {
      if (Clock::now() > deadline) {
        page.partial = true;
        break;
      }
      const auto end = bytes.find('\n', start);
      if (end == std::string::npos)
        break;
      try {
        if (end - start > kLineBytes)
          throw std::invalid_argument("oversized record");
        auto r = ParseRecord(bytes.substr(start, end - start));
        auto key = SortKey(r);
        if (r.run_id == f.run && NodeFile(f.name, r.node_name) &&
            r.robot_id == q.robot_id &&
            (q.node.empty() || q.node == r.node_name) &&
            (q.min_level.empty() || Rank(r.level) >= Rank(q.min_level)) &&
            r.ts_ms >= q.since_ms && (!q.until_ms || r.ts_ms <= q.until_ms) &&
            key < before &&
            (q.text.empty() || r.message.find(q.text) != std::string::npos)) {
          records.emplace(std::move(key), std::move(r));
          if (records.size() > q.limit + 1)
            records.erase(std::prev(records.end()));
        }
      } catch (...) {
        ++page.invalid_records;
      }
      start = end + 1;
    }
  }
  const bool more = records.size() > q.limit;
  for (auto &pair : records) {
    if (page.records.size() == q.limit)
      break;
    page.records.push_back(std::move(pair.second));
  }
  if (more && !page.records.empty())
    page.next_cursor = Cursor(page.records.back());
  return page;
}
LogUpdates ReadLogUpdates(const LogQuery &q, const std::string &cursor) {
  if (!Id(q.robot_id) || (!q.node.empty() && !Id(q.node)) ||
      (!q.run_id.empty() && !Id(q.run_id)) ||
      (!q.min_level.empty() && !Rank(q.min_level)) || q.text.size() > 256 ||
      q.limit < 1 || q.limit > 1000 || q.scan_bytes < kLineBytes ||
      q.scan_bytes > 32 * 1024 * 1024 || q.budget_ms < 1 ||
      q.budget_ms > 1000 || (q.until_ms && q.since_ms > q.until_ms))
    throw std::invalid_argument("invalid log update query");
  const Json scope = Json::array({1, q.robot_id, q.run_id, q.node,
                                 q.min_level, q.text, q.since_ms, q.until_ms});
  using FileKey = std::tuple<std::string, std::uint64_t, std::uint64_t>;
  struct Position { std::uint64_t offset, size; };
  std::map<FileKey, Position> previous, positions;
  std::size_t next = 0;
  if (!cursor.empty()) {
    if (cursor.size() > 32768 || cursor.size() % 2 ||
        cursor.find_first_not_of("0123456789abcdef") != std::string::npos)
      throw std::invalid_argument("invalid log update cursor");
    std::string bytes;
    auto nibble = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    for (std::size_t i = 0; i < cursor.size(); i += 2)
      bytes += char((nibble(cursor[i]) << 4) | nibble(cursor[i + 1]));
    auto state = Json::parse(bytes);
    if (!state.is_array() || state.size() != 3 || state[0] != scope ||
        !state[1].is_number_unsigned() || !state[2].is_array() || state[2].size() > 128)
      throw std::invalid_argument("log update cursor does not match query");
    next = state[1].get<std::size_t>();
    for (const auto &entry : state[2]) {
      if (!entry.is_array() || entry.size() != 5 || !entry[0].is_string() ||
          !Id(entry[0].get<std::string>()))
        throw std::invalid_argument("invalid log update position");
      for (std::size_t i = 1; i < 5; ++i)
        if (!entry[i].is_number_unsigned())
          throw std::invalid_argument("invalid log update position");
      const auto offset = entry[3].get<std::uint64_t>(), size = entry[4].get<std::uint64_t>();
      if (offset > size || size > std::uint64_t(INT64_MAX))
        throw std::invalid_argument("invalid log update offset");
      if (!previous.emplace(FileKey{entry[0].get<std::string>(), entry[1].get<std::uint64_t>(),
                                    entry[2].get<std::uint64_t>()}, Position{offset, size}).second)
        throw std::invalid_argument("duplicate log update position");
    }
  }
  LogUpdates page;
  Fd root(Root(q.directory, q.robot_id, false));
  if (root.value < 0) { page.error = "日志目录不可用，请检查日志存储配置。"; return page; }
  page.available = true;
  struct File { std::string run, name; FileKey key; std::uint64_t size; };
  std::vector<File> files;
  std::set<std::string> nodes;
  const auto deadline = Clock::now() + std::chrono::milliseconds(q.budget_ms);
  std::vector<std::string> runs;
  if (!q.run_id.empty()) runs.push_back(q.run_id);
  else {
    const auto list = ListRuns(q.directory, q.robot_id);page.partial = list.partial;
    for (const auto &r : list.runs) runs.push_back(r.run_id);
  }
  for (const auto &run : runs) {
    Fd folder(Root(q.directory, q.robot_id, false, run));
    if (folder.value < 0) { page.partial = true; continue; }
    DIR *dir = fdopendir(dup(folder.value));
    if (!dir) { page.partial = true; continue; }
    std::size_t entries = 0;
    while (auto *e = readdir(dir)) {
      if (++entries > 4096 || files.size() >= 128) { page.partial = true; break; }
      const std::string name = e->d_name;
      if (name.size() < 7 || name.size() > 160 || name.substr(name.size() - 6) != ".jsonl" ||
          name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") != std::string::npos ||
          (!q.node.empty() && !NodeFile(name, q.node))) continue;
      struct stat st {};
      if (fstatat(folder.value, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) ||
          !S_ISREG(st.st_mode) || st.st_size < 0) continue;
      FileKey key{run, std::uint64_t(st.st_dev), std::uint64_t(st.st_ino)};
      files.push_back({run, name, key, std::uint64_t(st.st_size)});
    }
    closedir(dir);
    if (files.size() >= 128) break;
  }
  std::sort(files.begin(), files.end(), [](const auto &a, const auto &b) {
    return std::tie(a.run, a.name) < std::tie(b.run, b.name);
  });
  for (const auto &f : files) {
    auto old = previous.find(f.key);
    const auto offset = old == previous.end() ? 0 : old->second.offset;
    positions[f.key] = {offset <= f.size ? offset : 0, f.size};
    if (offset > f.size) page.partial = true; // Truncation: restart and deduplicate in the client.
  }
  for (const auto &old : previous)
    if (!positions.count(old.first)) page.partial = true; // Retention/rotation removed a tracked inode.
  std::size_t resume = 0;
  for (std::size_t n = 0; n < files.size(); ++n) {
    const auto index = (next + n) % files.size();
    const auto &f = files[index];auto &position = positions.at(f.key);
    resume = (index + 1) % files.size();
    if (!cursor.empty() && position.offset == f.size && previous.count(f.key)) continue;
    if (!cursor.empty() && (page.records.size() >= q.limit || page.scanned_bytes >= q.scan_bytes || Clock::now() > deadline)) {
      page.has_more = true;resume = index;break;
    }
    Fd folder(Root(q.directory, q.robot_id, false, f.run));
    Fd file(folder.value < 0 ? -1 : openat(folder.value, f.name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    try { Regular(file.value); } catch (...) { page.partial = true;continue; }
    struct stat st {};
    if (fstat(file.value, &st) || std::uint64_t(st.st_dev) != std::get<1>(f.key) ||
        std::uint64_t(st.st_ino) != std::get<2>(f.key) || std::uint64_t(st.st_size) < f.size) {
      page.partial = true;continue;
    }
    if (cursor.empty()) {
      // Baseline ends at the last complete line; a pending write is read later.
      const auto count = std::min<std::uint64_t>(f.size, kLineBytes);
      std::string tail(count, '\0');
      const auto got = pread(file.value, tail.data(), count, f.size - count);
      if (got < 0) { page.partial = true;continue; }
      tail.resize(got);const auto newline = tail.rfind('\n');
      position.offset = newline == std::string::npos ? 0 : f.size - count + newline + 1;
      std::string head(kLineBytes, '\0');
      const auto read = pread(file.value, head.data(), head.size(), 0);
      if (read > 0) {
        head.resize(read);const auto end = head.find('\n');
        if (end != std::string::npos) try {
          const auto record = ParseRecord(head.substr(0, end));
          if (record.robot_id == q.robot_id && record.run_id == f.run && NodeFile(f.name, record.node_name))
            nodes.insert(record.node_name);
        } catch (...) {}
      }
      continue;
    }
    while (position.offset < f.size && page.records.size() < q.limit &&
           page.scanned_bytes < q.scan_bytes && Clock::now() <= deadline) {
      const auto count = std::min<std::uint64_t>({f.size - position.offset,
          std::uint64_t(64 * 1024), std::uint64_t(q.scan_bytes - page.scanned_bytes)});
      if (!count) break;
      std::string bytes(count, '\0');
      ssize_t got;
      do { got = pread(file.value, bytes.data(), count, position.offset); } while (got < 0 && errno == EINTR);
      if (got <= 0) { page.partial = true;break; }
      bytes.resize(got);page.scanned_bytes += got;
      std::size_t start = 0;
      while (start < bytes.size() && page.records.size() < q.limit && Clock::now() <= deadline) {
        const auto end = bytes.find('\n', start);
        if (end == std::string::npos) break;
        try {
          auto r = ParseRecord(bytes.substr(start, end - start));
          if (r.robot_id == q.robot_id && r.run_id == f.run && NodeFile(f.name, r.node_name)) {
            nodes.insert(r.node_name);
            if ((q.node.empty() || r.node_name == q.node) &&
                (q.min_level.empty() || Rank(r.level) >= Rank(q.min_level)) &&
                r.ts_ms >= q.since_ms && (!q.until_ms || r.ts_ms <= q.until_ms) &&
                (q.text.empty() || r.message.find(q.text) != std::string::npos)) page.records.push_back(std::move(r));
          }
        } catch (...) { ++page.invalid_records; }
        start = end + 1;
      }
      position.offset += start;
      if (!start) {
        // A valid writer's unfinished line fits kLineBytes. Do not consume it.
        if (bytes.size() >= kLineBytes) { position.offset += bytes.size();++page.invalid_records;page.partial = true; }
        break;
      }
    }
    if (position.offset < f.size) {
      // Only complete unread lines constitute backlog; an unfinished tail waits
      // for a later poll instead of making the browser spin.
      char last = 0;
      if (pread(file.value, &last, 1, f.size - 1) == 1 &&
          (last == '\n' || f.size - position.offset >= kLineBytes)) page.has_more = true;
    }
  }
  Json entries = Json::array();
  for (const auto &p : positions)
    entries.push_back(Json::array({std::get<0>(p.first), std::get<1>(p.first), std::get<2>(p.first), p.second.offset, p.second.size}));
  const auto state = Json::array({scope, resume, entries}).dump();
  if (state.size() > 16384) throw std::invalid_argument("log scope too broad; select a run or node");
  for (unsigned char c : state) { page.cursor += "0123456789abcdef"[c >> 4];page.cursor += "0123456789abcdef"[c & 15]; }
  std::sort(page.records.begin(), page.records.end(), [](const auto &a, const auto &b) { return SortKey(a) > SortKey(b); });
  page.nodes.assign(nodes.begin(), nodes.end());
  return page;
}
} // namespace openember::logging
