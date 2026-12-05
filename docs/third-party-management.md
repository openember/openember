# 第三方库管理

本文说明 OpenEmber 如何统一获取、缓存与构建第三方源码，以及如何与 Kconfig / CMake 联动。**版本号与下载 URL 的唯一事实来源**为 `cmake/Dependencies.cmake`；业务代码不应手写版本字符串。

## 设计要点（结论摘要）

| 项目 | 约定 |
|------|------|
| 版本与 URL | 仅在 `cmake/Dependencies.cmake` 钉死；升级只改该处并重新配置。 |
| 本地缓存 | `third_party/<cache-key>.tar.gz` 或 `.zip`；FETCH 模式下**先查缓存再联网**，下载仍落盘到 `third_party/`。 |
| 构建树路径 | `build/_deps/<上游解压顶层目录名>/`，与 GitHub 等官方归档一致（**不再**使用 FetchContent 的 `openember_*-src` 风格目录名）。 |
| Kconfig | `third_party/Kconfig`：**全部 `OPENEMBER_THIRD_PARTY_BUNDLE_*` 列出**；必选项由 `OPENEMBER_TP_LINK_*` + `select` 锁定；可选预取见 `openember_third_party_prefetch_unused_bundles()`。 |
| 默认行为 | 未出现在 `.config` 中的 bundle 符号由 `cmake/OpenEmberThirdPartyBundleDefaults.cmake` 视为 **ON**（与历史「默认拉取」一致）；新 hiredis 默认跟随 Redis 组件，关闭时不获取。 |
| 生成 CMake 缓存 | `scripts/kconfig/genconfig.sh` 将 Kconfig 选项写入 `build/config.cmake`（`FORCE`）。 |

实现辅助：`cmake/ThirdPartyArchive.cmake`（解压/下载）、各 `cmake/Get*.cmake`（`openember_third_party_prepare_stage` + `add_subdirectory`）。

## 模式：`OPENEMBER_THIRD_PARTY_MODE`

- **FETCH**：优先 `third_party/` 已有归档；否则下载到 `third_party/` 再解压到 `build/_deps/...`。
- **VENDOR**：将归档放入 `third_party/`，或设置各库对应的 `*_LOCAL_SOURCE` 指向已解压目录。
- **SYSTEM**：使用系统已安装的包（企业/Yocto 等）；不下载。若某库在 SYSTEM 下未找到，配置阶段报错。

## 官方维护的第三方清单（插件式管理）

下列库均由项目 **钉版本、提供 Get 脚本与（适用时）BUNDLE 开关**，可按需启用；**未在下列单独列「何时解析」的**，在根 `CMakeLists.txt` 的 `openember_third_party_resolve_*` / `openember_transport_resolve_*` 中有明确调用条件。

| 上游 | CMake 版本变量（节选） | 脚本 | 典型启用条件 / 备注 |
|------|------------------------|------|---------------------|
| [nlohmann/json](https://github.com/nlohmann/json) | `OPENEMBER_NLOHMANN_JSON_VERSION` | `GetNlohmannJson.cmake` | 全局 JSON（`ember_json_config.h`） |
| [hiredis](https://github.com/redis/hiredis) | `OPENEMBER_HIREDIS_*` | `GetHiredis.cmake` | 可选 `OPENEMBER_COMPONENT_DATABASE_REDIS=ON`，固定归档 SHA256，BSD 许可证 |
| [SQLite amalgamation](https://www.sqlite.org/) | `OPENEMBER_SQLITE_*` | `GetSqlite.cmake` | 全局解析（config 等使用） |
| [yaml-cpp](https://github.com/jbeder/yaml-cpp) | `OPENEMBER_YAMLCPP_VERSION` | `GetYamlCpp.cmake` | `OPENEMBER_WITH_YAMLCPP=ON` |
| [Asio](https://github.com/chriskohlhoff/asio) standalone | `OPENEMBER_ASIO_TAG` | `GetAsio.cmake` | `OPENEMBER_WITH_ASIO=ON` |
| [spdlog](https://github.com/gabime/spdlog) | `OPENEMBER_SPDLOG_VERSION` | `GetSpdlog.cmake` | `OPENEMBER_LOG_BACKEND=SPDLOG` |
| [Eclipse Paho MQTT C](https://github.com/eclipse-paho/paho.mqtt.c) | `OPENEMBER_PAHO_MQTT_C_VERSION` | `GetPahoMqttC.cmake` | `OPENEMBER_COMPONENT_MQTT=ON` |
| [Mongoose](https://github.com/cesanta/mongoose) | `OPENEMBER_MONGOOSE_VERSION` | `GetMongoose.cmake` | web_console 等 |
| [NNG](https://github.com/nanomsg/nng) | `OPENEMBER_NNG_VERSION` | `GetNng.cmake` | `OPENEMBER_MSGBUS_USE_NNG=ON` |
| [LCM](https://github.com/lcm-proj/lcm) | `OPENEMBER_LCM_VERSION` | `GetLcm.cmake` | `OPENEMBER_MSGBUS_USE_LCM=ON` |
| [libzmq](https://github.com/zeromq/libzmq) | `OPENEMBER_LIBZMQ_VERSION` | `GetLibzmq.cmake` | msgbus ZMQ 后端选用时 |
| [cppzmq](https://github.com/zeromq/cppzmq) | `OPENEMBER_CPPZMQ_VERSION` | `GetCppZmq.cmake` | 同上 |
| [zenoh-c](https://github.com/eclipse-zenoh/zenoh-c) | `OPENEMBER_ZENOHC_VERSION` | `GetZenohC.cmake` | `OPENEMBER_COMPONENT_TRANSPORT=ON`（默认）等；需 **Rust/Cargo** |
| [zenoh-cpp](https://github.com/eclipse-zenoh/zenoh-cpp) | `OPENEMBER_ZENOHCXX_VERSION` | `GetZenohCpp.cmake` | Transport 组件（`openember::transport`）；依赖 zenoh-c |
| [ruckig](https://github.com/pantor/ruckig) | `OPENEMBER_RUCKIG_VERSION` | `GetRuckig.cmake` | `OPENEMBER_WITH_RUCKIG=ON`（默认关；C++20 库） |

> 链接业务目标时按需 `target_link_libraries(... yaml-cpp::yaml-cpp)`、`target_link_libraries(... ruckig::ruckig)` 等；并非所有目标都会自动链接全部可选库。

## Kconfig：`Third party`

- 菜单位于顶层 **Third party**，在 `Middleware Layer`、`Components Layer` 与 `Platform Layer` 之后加载，以便功能选择先定义，再由隐藏的 `OPENEMBER_TP_LINK_*` 选项锁定必需依赖。
- **清单**：`Dependencies.cmake` 中钉死的第三方均在菜单中列出（不再用 `depends on` 隐藏条目）。
- **必选**：与当前功能绑定的库由隐藏的 `OPENEMBER_TP_LINK_*` 配置通过 **`select`** 强制勾选；在 `menuconfig` 中表现为 **`<*>`（built-in）且不可取消**。
- **可选**：未绑定当前功能的库默认为关；若手动勾选，则在 **FETCH/VENDOR** 下仅 **预取**（下载到 `third_party/`、解压到 `build/_deps/`），**不参与** 对应 `add_subdirectory` 编译，除非后续在别处启用该功能。实现见 `openember_third_party_prefetch_unused_bundles()`。
- **SYSTEM**：不预取；仍按各 `resolve_*` 使用系统包。
- 详见 `third_party/Kconfig` 与 `scripts/kconfig/genconfig.sh`。

## 本地源码覆盖（`*_LOCAL_SOURCE`）

在 **FETCH / VENDOR** 下，可为部分库设置 **已解压源码路径**，跳过从 `third_party/` 归档或网络获取。变量在 `cmake/Dependencies.cmake` 中声明为 `CACHE PATH`。

### SQLite（`OPENEMBER_SQLITE_LOCAL_SOURCE`）

- 指向**已解压的 amalgamation 目录**（根目录或子目录中需存在 `sqlite3.c`），与 `GetSqlite.cmake` 的查找逻辑一致。
- **合并包**（单目录内含 `sqlite3.c` / `sqlite3.h`）由 [sqlite.org](https://www.sqlite.org/download.html) 发布；`Dependencies.cmake` 中的版本与 URL 以 amalgamation 为准。
- [GitHub `sqlite/sqlite`](https://github.com/sqlite/sqlite) 的 **tag 源码归档是完整开发树**，不是 amalgamation，**不能**直接当作 `OPENEMBER_SQLITE_LOCAL_SOURCE` 使用，除非自行生成或整理出含 `sqlite3.c` 的目录。

### Eclipse Paho MQTT C（`PAHO_MQTT_C_LOCAL_SOURCE`）

- 与多数 `OPENEMBER_*_LOCAL_SOURCE` 命名不同，沿用 **Paho / CMake 生态** 常见变量名。
- 指向已解压的 **paho.mqtt.c** 工程根目录（含 `CMakeLists.txt`），由 `GetPahoMqttC.cmake` 读取；设置后**不再**使用 `third_party/paho.mqtt.c-*.tar.gz` 与网络下载。

## 目录约定

| 路径 | 含义 |
|------|------|
| `third_party/<cache-key>.tar.gz` \| `.zip` | 离线缓存（FETCH 下载落盘位置） |
| `build/_deps/<上游顶层目录>/` | 解压后的源码树 |
| `build/_deps/<上游顶层目录>-build/` | `add_subdirectory` 的二进制目录 |

## 升级流程（简要）

1. 在 `cmake/Dependencies.cmake` 中更新版本与 URL（及必要时 `*_CACHE_KEY` / `*_STAGE_DIR_NAME`）。
2. 准备新版本归档并重新 `cmake`；带版本号的旧归档可以保留。
3. 全量编译与链接验证。

### Zenoh 1.10.1

2026-10-23 将 zenoh-c / zenoh-cpp 从 1.9.0 统一升级到 1.10.1，使用固定 release tag，不跟随 main。上游发布说明：[zenoh-c](https://github.com/eclipse-zenoh/zenoh-c/releases/tag/1.10.1)、[zenoh-cpp](https://github.com/eclipse-zenoh/zenoh-cpp/releases/tag/1.10.1)。EmberLite 对应使用 zenoh-pico 1.10.1。

zenoh-c 1.10.1 的 `rust-toolchain.toml` 指定 Rust 1.97.1；推荐安装 `rustup toolchain install 1.97.1 --profile minimal`，不需要更改全局默认 toolchain。项目继续读取上游工具链文件；显式 `OPENEMBER_ZENOHC_CARGO_CHANNEL` 覆盖仍有效。

重新配置会选择 `_deps/zenoh-c-1.10.1` 和 `_deps/zenoh-cpp-1.10.1`，不会先删除旧版目录或归档。若设置了 `*_LOCAL_SOURCE` 或使用 SYSTEM 模式，必须自行确认实际源码 / 安装库版本。建议在 `build-regression/` 运行构建和 CTest，验证后再重新构建产品 `build/`；仅修改版本文件不会更新已有可执行文件。

2026-10-23 在 Linux x86_64 上验证：Rust 1.97.1、CMake / Cargo 并发均限制为 2，`build-regression` 全量构建通过，CTest 7/7 通过。使用 EmberLite 构建的 zenoh-pico 1.10.1 静态库编译上游 `z_pub.c`，通过本机 TCP 向 OpenEmber transport listener 发布三条原始消息，全部接收。此项是单向传输冒烟验证，不代表已完成 EmberLite Link / Nanopb 应用层互通或嵌入式目标验证；消息绑定仍使用本地 openember-msgs checkout。

## 日志后端（`OPENEMBER_LOG_BACKEND`）

| 值 | 说明 |
|----|------|
| `SPDLOG` | 默认；C++ `spdlog` |
| `BUILTIN` | 自研轻量实现（stderr） |

生成头：`${CMAKE_BINARY_DIR}/include/ember_log_backend.h`。

## JSON

- 固定使用 **nlohmann/json**；宏见 `ember_json_config.h`（`OPENEMBER_JSON_USE_NLOHMANN_JSON`）。

## 代码接入原则

- 仅引入当前能力所需的最小依赖集合。
- 通过 CMake 变量或导入目标暴露 include/link，避免在核心代码硬编码路径。

## 相关设计文档

- Msgbus 集成 **Zenoh**（Rust 核心 + C/C++/Python 绑定）：见 `docs/architecture/msgbus-zenoh-integration.md`。

## 数据库客户端

SQLite / Redis 产品 API 与运行约定见[通用数据库持久化](design/database-persistence.md)。hiredis 的 `OPENEMBER_HIREDIS_LOCAL_SOURCE` 指向包含 `hiredis.h` 的源码目录；SYSTEM 模式通过 `OPENEMBER_HIREDIS_ROOT` 查找安装前缀（>= 1.2）。仅选择 bundle 而关闭 Redis 时只准备源码。升级固定归档时须同时更新 `Dependencies.cmake` 中的版本、URL、SHA256 和 `.gitignore` 例外。
