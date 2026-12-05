# 通用数据库持久化

状态：已实现。框架提供存储工具，产品工程定义业务数据与生命周期。

## 职责边界

| 框架提供 | 产品负责 |
|---|---|
| SQLite 连接、参数绑定、类型读取、事务、迁移、在线备份 | 路径、表结构、迁移 SQL、读写时机、业务校验、保留与备份策略 |
| 可选 Redis 同步客户端、认证、超时、二进制参数与结构化回复 | 服务部署、访问凭据、键空间、过期策略、RDB/AOF、重连和幂等策略 |
| `Error` 分类、原生错误码、Redis 结果不确定标记 | 告警、重试、降级及故障恢复 |

SQLite 默认开启，无独立数据库进程；Redis 默认关闭。二者共享错误类型，但不抽象成可互换的 CRUD 后端：SQL 事务、表迁移与 Redis 键/命令的语义不同。首版不提供 ORM、连接池、后台线程、Link 服务或自动建业务表。组件不依赖 Node、Link、消息包或 YAML。

累计里程、使用计数、运行时间等需要设备重启后保留的业务状态，优先使用 SQLite。高频临时共享状态可按需使用 Redis；启用 Redis 客户端本身不保证数据落盘。

## 构建与依赖

Kconfig 的 Components Layer：

```ini
CONFIG_OPENEMBER_COMPONENT_DATABASE_SQLITE=y
# CONFIG_OPENEMBER_COMPONENT_DATABASE_REDIS is not set
```

CMake 同名开关不带 `CONFIG_` 前缀：`OPENEMBER_COMPONENT_DATABASE_SQLITE=ON`、`OPENEMBER_COMPONENT_DATABASE_REDIS=OFF`。旧 `.config` 缺失这两个符号时也采用上述默认值。产品目标显式链接：

```cmake
target_link_libraries(my_product PRIVATE openember::database_sqlite)
# 启用 Redis 后才能链接：openember::database_redis
```

SQLite 复用框架现有依赖，优先静态链接 `sqlite3-static`。关闭数据库组件只关闭 C++ 包装层，框架其他模块仍可能需要 SQLite。Redis 使用 hiredis >= 1.2，FETCH/VENDOR 固定 1.3.0，归档校验 SHA256；版本、URL、摘要在 `cmake/Dependencies.cmake`。仓库保留该小型归档，支持离线构建。

Redis 关闭且未手动选择 hiredis bundle 时，不下载、不解压、不编译 hiredis。启用 Redis 时，Kconfig 自动选择 `OPENEMBER_THIRD_PARTY_BUNDLE_HIREDIS`；仅用 CMake 时默认跟随 Redis 开关。手动选择 bundle 但关闭 Redis，仅预取源码。SYSTEM 模式可通过 `OPENEMBER_HIREDIS_ROOT` 指定安装前缀，FETCH/VENDOR 可用 `OPENEMBER_HIREDIS_LOCAL_SOURCE` 指定已有源码。只编译客户端，不部署服务。hiredis BSD 许可证随安装输出保存。

## SQLite 产品接入

头文件：`openember/database/sqlite.hpp`。命名空间：`openember::database`。需要 C++17。

```cpp
#include "openember/database/sqlite.hpp"
using namespace openember::database;

// 在产品专用数据库 worker 中执行；路径由产品配置传入。
auto db = Sqlite::Open(state_path);
db.Migrate({{1, R"sql(
    CREATE TABLE counters (
        name TEXT PRIMARY KEY,
        value INTEGER NOT NULL CHECK(value >= 0)
    );
)sql"}});

auto tx = db.Begin(); // 默认 BEGIN IMMEDIATE
{
    auto write = db.Prepare(
        "INSERT INTO counters(name,value) VALUES(?,?) "
        "ON CONFLICT(name) DO UPDATE SET value=excluded.value");
    write.Bind(1, "operating_seconds").Bind(2, std::int64_t{120});
    write.Step();
}
tx.Commit();

auto read = db.Prepare("SELECT value FROM counters WHERE name=:name");
read.Bind(read.ParameterIndex(":name"), "operating_seconds");
if (read.Step()) {
    const auto seconds = read.Int64(0);
    // 将结果交给产品业务层。
    (void)seconds;
}
```

完整可运行示例：`examples/database/sqlite_state.cpp`，目标 `database_sqlite_state`。传入同一数据库路径连续运行两次，输出 `1`、`2`；示例自行定义表和更新策略。

### 默认值与 API 约定

- `Sqlite::Open` 默认 Create 模式，创建父目录；其他模式 Existing / ReadOnly 不创建目录或数据库。使用普通文件路径，包装层不提供 SQLite URI 配置。框架不选择默认目录或权限。
- 默认 `journal=Delete`、`synchronous=Full`、`foreign_keys=true`、`busy_timeout_ms=1000`。可显式改为 Wal / Normal；只读连接不修改 journal/synchronous。打开时验证请求的设置，失败抛错；`:memory:` 在 Delete 请求下使用 SQLite 的 memory journal。
- 默认 Delete 避免小型单写者业务产生 WAL 文件管理负担；需要多连接读写并发时可选 Wal。Full / Normal 的耐久性取决于 journal、文件系统和存储设备；业务按可接受的数据丢失窗口选择，参见 [SQLite 同步策略](https://www.sqlite.org/pragma.html#pragma_synchronous)。
- `Prepare` 只接受一条语句，拒绝追加第二条；`Execute` 仅用于不返回行的语句。可信、固定的多语句 SQL 使用 `ExecuteScript`；它本身不自动开启事务。业务值使用绑定参数，不能拼接进 SQL。
- 绑定下标从 1 开始，列下标从 0 开始。支持 NULL、有符号 64 位整数、范围内 uint64、有限 double、文本和 blob；文本/二进制支持 NUL，空值与 NULL 区分。超出 int64 的 uint64 被拒绝。
- `Step()` 返回 true 表示当前行，false 表示完成；完成或失败后重用必须 `Reset()`。默认 Reset 清空绑定，`Reset(false)` 保留绑定。列读取须有当前行，读方法严格检查类型；数值允许整数读为 double，不允许浮点静默截断为整数。文本/blob 返回拥有数据的副本。
- `Begin` 支持 Deferred / Immediate / Exclusive，不支持嵌套事务；未提交的 `Transaction` 析构时回滚。提交失败后可再次处理或让析构回滚。SQL 中直接 BEGIN/COMMIT/ROLLBACK/SAVEPOINT 被拒绝，应使用事务对象。
- 每个连接及其语句、事务属于创建连接的线程，包括销毁。移动对象不会改变线程归属；跨线程调用抛 Misuse。应在固定产品 worker 内打开并使用，不能把同一连接分发给可能切换 worker 的线程池任务。Statement 可安全比 Sqlite 句柄活得更久，但仍须在同一线程使用和销毁。

### 迁移与升级

`Migrate` 接受从版本 1 连续排列的**完整**迁移列表；在一个 Immediate 事务中执行所有待应用项，以 SQLite `PRAGMA user_version` 记录版本。再次调用不会重复应用；SQL 失败整体回滚。只升级，不自动降级；数据库版本高于当前列表时拒绝启动迁移。`user_version` 由包装层管理，产品不能直接写入。一个数据库的全部表共享同一套迁移序列。

已发布的迁移应保持不变，通过追加版本演进。系统 A/B 升级仍共享持久化数据分区，回滚软件必须能读取新 schema，或由产品提供经过验证的数据恢复流程。框架不会为了让旧软件启动而清空、重建或降级数据库。

### 数据目录、写入与备份

持久数据放在产品状态目录，例如 `/data/<product>/state/app.db`，不放在版本化 releases 目录或易被系统镜像覆盖的位置。目录归属和访问权限由产品安装器配置，数据库以运行账号权限创建。SQLite 文件应位于支持可靠锁与同步的本地文件系统。

磁盘 IO、锁等待和同步提交不进入运控实时线程或消息接收回调。产品选择检查点周期、批量事务和退出时的最后一次写入，明确非正常断电时允许丢失的最新增量。总里程计数还需产品自行处理有效里程来源、漂移抑制、估计重置与单调累计，数据库只保存已判定的状态。

`source.BackupTo(destination)` 使用 SQLite 在线备份 API，目标必须由产品显式打开，会被覆盖。拒绝同一数据库和活动事务；超时参数控制备份循环的重试预算，不是包含底层 IO/SQLite busy handler 的硬实时期限。产品负责选择备份路径、保留数量和恢复流程。不要在数据库运行时只复制 `.db` 文件，尤其是 WAL 模式；参见 [SQLite Online Backup API](https://www.sqlite.org/backup.html)。

## 可选 Redis

```cpp
#include "openember/database/redis.hpp"
using namespace openember::database;
RedisOptions options;
options.unix_socket = socket_path; // 或 host/port，默认 127.0.0.1:6379
options.username = configured_user;
options.password = configured_secret;
auto redis = Redis::Connect(options);
redis.Command({"SET", "product:status", "ready", "EX", "60"});
auto result = redis.Command({"GET", "product:status"});
if (result.type == RedisReply::Type::String) {
    // 使用 result.text；Nil 表示不存在，空字符串仍是 String。
}
```

- 同步 RESP2，支持 TCP / Unix socket、AUTH、SELECT、二进制安全 argv；连接与命令超时默认各 1000 ms。产品提供服务与凭据，不自动启动进程、不自动重连或重发。DNS 解析不受连接超时的严格约束；需要可预测行为时使用 IP 或 Unix socket。
- `RedisReply` 表示 Nil / String / Status / Integer / Array / Error，整数为 int64。顶层服务错误抛 `ErrorCode::Server`；EXEC 内每项错误保留为 Error，产品必须逐项检查。Redis 事务或脚本执行错误不等于 SQL 事务回滚。
- 连接断开、超时、协议错误或转换限制导致结果不可用时，关闭连接；`OutcomeUnknown()` 表示命令可能已执行。对 INCR 等非幂等写操作不能盲目重发，产品应重新连接并核对状态或使用业务幂等标识。
- 默认命令参数总字节上限 1 MiB，回复内容转换上限 4 MiB、4096 个节点、32 层嵌套；选项可调整。hiredis 解析时限制数组元素数量，其他回复限制在解码后检查，**不是网络接收总内存的硬上限**。只连接受信服务并限制查询规模。
- 单连接属于创建线程。首版不含 TLS、RESP3、Pub/Sub、MONITOR、复制流、Cluster/Sentinel 或异步接口；模式切换命令会被拒绝。需要加密传输时由产品提供受保护的网络通道。
- Redis 数据耐久性由外部服务器 RDB/AOF、fsync 与持久卷配置决定，参见 [Redis persistence](https://redis.io/docs/latest/operate/oss_and_stack/management/persistence/)。客户端 Command 成功并不自行增加服务器的落盘保证。

## 错误与验证

捕获 `openember::database::Error`，使用 `Code()` 区分 Busy / Constraint / ReadOnly / Corrupt / Io / Connection / Timeout / Server / Limit 等，`NativeCode()` 提供原生码。错误文本不包含 SQL、绑定数据、密码或 Redis 服务端错误正文；业务不要自行把这些内容写入日志。损坏文件返回错误，不删除原文件。

独立测试无需启动框架服务：

```sh
cmake -S components/database/test -B build/database-test
cmake --build build/database-test --parallel 2
ctest --test-dir build/database-test --output-on-failure
```

启用 Redis 测试加 `-DOPENEMBER_COMPONENT_DATABASE_REDIS=ON`，指定可选的 `-DOPENEMBER_DATABASE_TEST_REDIS_SERVER=/path/to/redis-server` 才运行真实服务用例。测试只启动临时 Unix socket 实例，不接触系统服务。SQLite 默认独立测试使用系统开发库，也可设置 `OPENEMBER_DATABASE_TEST_SQLITE_SOURCE` 指向 amalgamation 目录验证随框架交付的版本。

覆盖参数绑定与类型、语句状态、事务回滚、迁移原子性/版本冲突、锁竞争、只读、备份、损坏文件、线程/生命周期、异常退出恢复、示例跨进程读取、Kconfig 导出，以及 Redis 断连/超时/协议限制/认证/EXEC/AOF 重启恢复。
