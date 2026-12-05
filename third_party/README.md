# third_party/

仓库**不**提交上游源码树；本目录用于**离线归档缓存**（与 `cmake/Dependencies.cmake` 中的版本钉死配合）。

## 命名

将上游发布的压缩包放在此目录，文件名与解压后的顶层目录一致：

- `paho.mqtt.c-1.3.16.tar.gz` 或 `paho.mqtt.c-1.3.16.zip` → 解压后为 `paho.mqtt.c-1.3.16/`

## 行为（以已实现 Paho 为先例）

- **FETCH**：若此处已有对应版本归档，则**不再联网**，直接解压到 `build/_deps/<name>-<version>/` 并构建；缺失时下载到本目录再解压。
- **VENDOR**：请将所需版本的 `.tar.gz` / `.zip` 放入本目录（无需事先解压）；构建时解压到 `build/_deps/`。亦可设置 CMake 缓存 `PAHO_MQTT_C_LOCAL_SOURCE` 指向已解压目录（覆盖归档逻辑）。

其他依赖仍可能使用 `download/_extracted/` 或 FetchContent 旧路径，迁移计划见 `TODO.md` 与 `docs/third-party-management.md`。

## Git

默认可将 `*.tar.gz` / `*.zip` 加入 `.gitignore`（体积大）；若团队希望提交固定归档，可去掉对应忽略规则。

## 可选 Redis 客户端归档

`hiredis-1.3.0.tar.gz` 是纳入版本管理的固定小型归档，用于产品离线构建。仅启用 Redis 或显式预取 bundle 时使用；版本、URL 和 SHA256 见 `cmake/Dependencies.cmake`，配置时校验摘要。上游 [redis/hiredis](https://github.com/redis/hiredis) 使用 BSD 许可证，原文在归档的 `COPYING`，客户端安装时一并复制。它不包含 Redis 服务进程。
