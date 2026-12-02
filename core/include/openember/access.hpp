#pragma once
#include <string>
namespace openember::access {
enum class Role { User, Maintainer };
bool InGroup(const std::string &username, const std::string &group);
Role ResolveRole(const std::string &username,
                 const std::string &maintainer_group);
const char *RoleName(Role role) noexcept;
// Per-user local service credential, mode 0600, atomically created if
// requested.
std::string PrivateToken(const std::string &path, bool create = false);
std::string TokenPath(const std::string &service);
bool SameSecret(const std::string &a, const std::string &b) noexcept;
} // namespace openember::access
