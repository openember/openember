#include "openember/access.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <filesystem>
#include <grp.h>
#include <pwd.h>
#include <stdexcept>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
namespace openember::access {
bool InGroup(const std::string &username, const std::string &group) {
  if (username.empty() || group.empty())
    return false;
  std::array<char, 65536> a{}, b{};
  passwd pw{}, *p = nullptr;
  struct group gr {
  }, *g = nullptr;
  if (getpwnam_r(username.c_str(), &pw, a.data(), a.size(), &p) || !p ||
      pw.pw_uid == 0 ||
      getgrnam_r(group.c_str(), &gr, b.data(), b.size(), &g) || !g)
    return false;
  int count = 0;
  getgrouplist(username.c_str(), pw.pw_gid, nullptr, &count);
  if (count < 1 || count > 65536)
    return false;
  std::vector<gid_t> groups(count);
  return getgrouplist(username.c_str(), pw.pw_gid, groups.data(), &count) >=
             0 &&
         std::find(groups.begin(), groups.begin() + count, gr.gr_gid) !=
             groups.begin() + count;
}
Role ResolveRole(const std::string &user, const std::string &group) {
  return InGroup(user, group) ? Role::Maintainer : Role::User;
}
const char *RoleName(Role role) noexcept {
  return role == Role::Maintainer ? "maintainer" : "user";
}
bool SameSecret(const std::string &a, const std::string &b) noexcept {
  unsigned v = a.size() ^ b.size();
  for (size_t i = 0; i < b.size(); ++i)
    v |= (i < a.size() ? a[i] : 0) ^ b[i];
  return v == 0;
}
std::string TokenPath(const std::string &service) {
  if (service.empty() ||
      service.find_first_not_of("abcdefghijklmnopqrstuvwxyz_-") !=
          std::string::npos)
    throw std::invalid_argument("invalid local service name");
  std::array<char, 65536> storage{};
  passwd record{}, *p = nullptr;
  if (getpwuid_r(geteuid(), &record, storage.data(), storage.size(), &p) || !p)
    throw std::runtime_error("service home unavailable");
  return std::string(p->pw_dir) + "/.config/openember/" + service +
         "/control.token";
}
std::string PrivateToken(const std::string &path, bool create) {
  if (create) {
    auto dir = std::filesystem::path(path).parent_path();
    std::filesystem::create_directories(dir);
    struct stat st {};
    if (lstat(dir.c_str(), &st) || !S_ISDIR(st.st_mode) ||
        st.st_uid != geteuid())
      throw std::runtime_error("unsafe service credential directory");
    if (chmod(dir.c_str(), 0700))
      throw std::runtime_error("credential directory permission denied");
  }
  int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0 && create && errno == ENOENT) {
    std::array<unsigned char, 32> bytes{};
    if (getrandom(bytes.data(), bytes.size(), 0) !=
        static_cast<ssize_t>(bytes.size()))
      throw std::runtime_error("service entropy unavailable");
    std::string value;
    for (auto b : bytes) {
      value += "0123456789abcdef"[b >> 4];
      value += "0123456789abcdef"[b & 15];
    }
    std::string tmp = path + ".XXXXXX";
    std::vector<char> name(tmp.begin(), tmp.end());
    name.push_back(0);
    int out = mkstemp(name.data());
    if (out < 0)
      throw std::runtime_error("cannot create service credential");
    bool ok = write(out, value.data(), value.size()) == 64 && fsync(out) == 0;
    close(out);
    int linked = ok ? link(name.data(), path.c_str()) : -1;
    int error = errno;
    unlink(name.data());
    if (!ok || (linked && error != EEXIST))
      throw std::runtime_error("cannot save service credential");
    return PrivateToken(path);
  }
  if (fd < 0)
    throw std::runtime_error("local service credential unavailable");
  struct stat st {};
  char raw[65]{};
  bool valid = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
               st.st_uid == geteuid() && !(st.st_mode & 0077) &&
               st.st_size == 64;
  auto n = valid ? read(fd, raw, sizeof(raw)) : -1;
  close(fd);
  std::string value(raw, n == 64 ? 64 : 0);
  if (value.size() != 64 ||
      value.find_first_not_of("0123456789abcdef") != std::string::npos)
    throw std::runtime_error("invalid private service credential");
  return value;
}
} // namespace openember::access
