#include "board.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <nlohmann/json.hpp>
#include <poll.h>
#include <set>
#include <signal.h>
#include <spawn.h>
#include <sstream>
#include <stdexcept>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
namespace openember::board {
namespace fs = std::filesystem;
using Json = nlohmann::json;
std::uint64_t UnixMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}
namespace {
std::string Line(const fs::path &p) {
  std::ifstream in(p);
  std::string s;
  std::getline(in, s);
  if (s.size() > 256)
    s.resize(256);
  return s;
}
std::string Canonical(const fs::path &p) {
  std::error_code ec;
  auto s = fs::canonical(p, ec);
  return ec ? p.string() : s.string();
}
bool Numeric(const std::string &s) {
  return !s.empty() && s.find_first_not_of("0123456789") == std::string::npos;
}
void Start(wire::Observation *o) {
  o->Clear();
  o->set_valid(true);
  o->set_sampled_unix_ms(UnixMs());
}
// Fixed argv, bounded execution/output; never interpolate paths into a shell.
std::string Run(std::vector<std::string> args) {
  int fds[2];
  if (pipe2(fds, O_CLOEXEC))
    throw std::runtime_error("cannot create inventory pipe");
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
  posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null",
                                   O_WRONLY, 0);
  posix_spawn_file_actions_addclose(&actions, fds[0]);
  posix_spawn_file_actions_addclose(&actions, fds[1]);
  std::vector<char *> argv;
  for (auto &a : args)
    argv.push_back(a.data());
  argv.push_back(nullptr);
  pid_t pid = -1;
  int rc = posix_spawnp(&pid, argv[0], &actions, nullptr, argv.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  close(fds[1]);
  if (rc) {
    close(fds[0]);
    throw std::runtime_error(args[0] + " unavailable");
  }
  fcntl(fds[0], F_SETFL, O_NONBLOCK);
  std::string out;
  int status = 0;
  bool exited = false, limited = false;
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (std::chrono::steady_clock::now() < until) {
    char buffer[4096];
    auto n = read(fds[0], buffer, sizeof(buffer));
    if (n > 0) {
      out.append(buffer, n);
      if (out.size() > 262144) {
        limited = true;
        break;
      }
      continue;
    }
    if (!exited)
      exited = waitpid(pid, &status, WNOHANG) == pid;
    if (exited && n == 0)
      break;
    pollfd p{fds[0], POLLIN, 0};
    poll(&p, 1, 20);
  }
  close(fds[0]);
  if (!exited) {
    kill(pid, SIGKILL);
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    };
    throw std::runtime_error(args[0] + " timeout/output limit");
  }
  if (limited || !WIFEXITED(status) || WEXITSTATUS(status))
    throw std::runtime_error(args[0] + " failed/output limit");
  return out;
}
std::string Text(const Json &n, const char *k) {
  return n.contains(k) && n[k].is_string() ? n[k].get<std::string>() : "";
}
std::uint64_t Number(const Json &n, const char *k) {
  if (!n.contains(k))
    return 0;
  if (n[k].is_number_unsigned())
    return n[k].get<std::uint64_t>();
  if (n[k].is_number_integer())
    return std::max<std::int64_t>(0, n[k].get<std::int64_t>());
  auto s = Text(n, k);
  return Numeric(s) ? std::stoull(s) : 0;
}
} // namespace
void SampleSerial(const Config &config, wire::SerialState &out,
                  const Roots &roots) {
  out.Clear();
  Start(out.mutable_observation());
  std::map<std::string, size_t> devices;
  for (const auto &spec : config.serial) {
    auto *p = out.add_ports();
    p->set_id(spec.id);
    p->set_label(spec.label);
    p->set_device(spec.device);
    struct stat st {};
    bool exists = stat(spec.device.c_str(), &st) == 0;
    p->set_exists(exists && S_ISCHR(st.st_mode));
    if (exists) {
      std::ostringstream mode;
      mode << std::oct << std::setw(4) << std::setfill('0')
           << (st.st_mode & 0777);
      p->set_mode(mode.str());
      p->set_readable(access(spec.device.c_str(), R_OK) == 0);
      p->set_writable(access(spec.device.c_str(), W_OK) == 0);
    }
    p->set_users_complete(true);
    devices[Canonical(spec.device)] = out.ports_size() - 1;
  }
  bool complete = true;
  std::error_code ec;
  size_t processes = 0, descriptors = 0;
  for (fs::directory_iterator it(roots.proc, ec), end; !ec && it != end;
       it.increment(ec)) {
    auto name = it->path().filename().string();
    if (!Numeric(name))
      continue;
    if (++processes > 8192) {
      complete = false;
      break;
    }
    std::error_code fd_ec;
    auto dir = it->path() / "fd";
    fs::directory_iterator fd(dir, fd_ec), fd_end;
    if (fd_ec) {
      if (fd_ec != std::errc::no_such_file_or_directory)
        complete = false;
      continue;
    }
    std::set<size_t> matched;
    for (; !fd_ec && fd != fd_end; fd.increment(fd_ec)) {
      if (++descriptors > 131072) {
        complete = false;
        break;
      }
      std::error_code link_ec;
      auto target = fs::read_symlink(fd->path(), link_ec);
      if (link_ec) {
        if (link_ec != std::errc::no_such_file_or_directory)
          complete = false;
        continue;
      }
      if (target.string().rfind("/dev/", 0) != 0)
        continue;
      auto found = devices.find(Canonical(target));
      if (found != devices.end())
        matched.insert(found->second);
    }
    if (fd_ec || descriptors > 131072) {
      complete = false;
      if (descriptors > 131072)
        break;
    }
    for (auto i : matched) {
      auto *p = out.mutable_ports(i);
      if (p->users_size() >= 16) {
        complete = false;
        continue;
      }
      auto *u = p->add_users();
      u->set_pid(std::stoul(name));
      u->set_command(Line(it->path() / "comm"));
    }
  }
  if (ec)
    complete = false;
  for (auto &p : *out.mutable_ports())
    p.set_users_complete(complete);
  if (!complete)
    out.mutable_observation()->set_error(
        "process visibility incomplete; no observed user does not prove idle");
}
void SampleUsb(wire::UsbState &out, const Roots &roots) {
  out.Clear();
  Start(out.mutable_observation());
  std::error_code ec;
  for (fs::directory_iterator it(fs::path(roots.sys) / "bus/usb/devices", ec),
       end;
       !ec && it != end; it.increment(ec)) {
    auto path = it->path();
    auto vendor = Line(path / "idVendor");
    if (vendor.empty())
      continue;
    if (out.devices_size() >= 256) {
      out.mutable_observation()->set_error("USB list truncated");
      break;
    }
    auto *d = out.add_devices();
    d->set_name(path.filename().string());
    d->set_product(Line(path / "product"));
    d->set_vendor_id(vendor);
    d->set_product_id(Line(path / "idProduct"));
    d->set_speed_mbps(Line(path / "speed"));
    d->set_serial(Line(path / "serial"));
  }
  if (ec) {
    out.mutable_observation()->set_valid(false);
    out.mutable_observation()->set_error("USB inventory unavailable: " +
                                         ec.message());
  }
  std::sort(out.mutable_devices()->begin(), out.mutable_devices()->end(),
            [](auto &a, auto &b) { return a.name() < b.name(); });
}
void SampleStorage(wire::StorageState &out) {
  out.Clear();
  Start(out.mutable_observation());
  try {
    auto tree = Json::parse(
        Run({"lsblk", "-J", "-b", "-o",
             "NAME,PATH,TYPE,SIZE,MODEL,SERIAL,TRAN,MOUNTPOINT,FSTYPE"}));
    std::function<void(const Json &, bool)> add = [&](const Json &n,
                                                      bool parent_usb) {
      if (out.devices_size() >= 256)
        return;
      auto type = Text(n, "type");
      bool usb = parent_usb || Text(n, "tran") == "usb";
      if (type != "loop" && type != "rom") {
        auto *d = out.add_devices();
        d->set_path(Text(n, "path"));
        d->set_type(type);
        d->set_size_bytes(Number(n, "size"));
        d->set_model(Text(n, "model"));
        d->set_serial(Text(n, "serial"));
        d->set_transport(Text(n, "tran"));
        d->set_filesystem(Text(n, "fstype"));
        d->set_mount_point(Text(n, "mountpoint"));
        d->set_usb(usb);
      }
      if (n.contains("children"))
        for (auto &c : n["children"])
          add(c, usb);
    };
    for (auto &n : tree.at("blockdevices"))
      add(n, false);
    // Probe only mounted local block filesystems from this inventory. In
    // particular, do not traverse unrelated FUSE or hard NFS mounts via df.
    const std::set<std::string> local{"ext2", "ext3", "ext4",  "xfs",  "btrfs",
                                      "f2fs", "vfat", "exfat", "ntfs", "ntfs3"};
    std::vector<std::string> args{"df", "-B1", "-P", "-l", "--"};
    std::set<std::string> mounts;
    for (const auto &d : out.devices())
      if (local.count(d.filesystem()) && !d.mount_point().empty() &&
          mounts.insert(d.mount_point()).second)
        args.push_back(d.mount_point());
    if (!mounts.empty())
      try {
        std::map<std::string, std::array<std::uint64_t, 3>> usage;
        std::istringstream lines(Run(args));
        std::string line;
        std::getline(lines, line);
        while (std::getline(lines, line)) {
          std::istringstream row(line);
          std::string dev, total, used, avail, percent, mount;
          row >> dev >> total >> used >> avail >> percent;
          std::getline(row, mount);
          auto start = mount.find_first_not_of(' ');
          if (start != std::string::npos && Numeric(total) && Numeric(used) &&
              Numeric(avail))
            usage[mount.substr(start)] = {std::stoull(total), std::stoull(used),
                                          std::stoull(avail)};
        }
        for (auto &d : *out.mutable_devices())
          if (auto u = usage.find(d.mount_point()); u != usage.end()) {
            d.set_usage_valid(true);
            d.set_total_bytes(u->second[0]);
            d.set_used_bytes(u->second[1]);
            d.set_available_bytes(u->second[2]);
            if (u->second[0])
              d.set_usage_ratio(double(u->second[1]) / u->second[0]);
          }
      } catch (const std::exception &e) {
        out.mutable_observation()->set_error(
            std::string("Local filesystem usage unavailable: ") + e.what());
      }
    if (out.devices_size() >= 256)
      out.mutable_observation()->set_error("storage inventory truncated");
  } catch (const std::exception &e) {
    out.mutable_observation()->set_valid(false);
    out.mutable_observation()->set_error(e.what());
  }
}
} // namespace openember::board
