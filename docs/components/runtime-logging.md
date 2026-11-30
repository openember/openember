# Runtime 日志：第一版

本版的公共能力位于 `components/logging`，产品工程直接使用 `Logger` / `LOG_*`。采用**每个进程节点独立文件、模块通过 logger_name 区分、Web 按时间合并**的方式。避免多个进程争写同一个文件，也不为每个模块创建文件。不增加日志守护进程。

## 接入与配置

在 launch 中声明：

```yaml
runtime:
  robot_id: MY_ROBOT
  link:
    listen: tcp/127.0.0.1:7547
  logging:
    directory: /home/robot/.local/state/openember/log
    level: info
    rotate_mb: 2
    backups: 3
    queue_capacity: 2048
```

目录必须为绝对路径，可以使用 launch 的 `${env:NAME}` 展开。使用普通运行账户有写权限的本地存储，不默认要求 `/var/log` 或 root。`level` 为 debug/info/warn/error；单文件 1–64 MiB，备份 1–16 份，异步队列 1–8192 条。默认 2 MiB、3 份备份、2048 条队列；不提供 stdout/stderr 自动采集开关，旧配置中的 `capture_console` 应删除。

launch_manager 将配置转成所有子进程继承的 `OPENEMBER_LOG_DIR`、`OPENEMBER_LOG_ROBOT`、`OPENEMBER_LOG_NODE`、`OPENEMBER_LOG_LEVEL`、`OPENEMBER_LOG_ROTATE_MB`、`OPENEMBER_LOG_BACKUPS`、`OPENEMBER_LOG_QUEUE`、`OPENEMBER_LOG_CONNECT`。独立启动也可使用这些变量；实时发布地址仅接受本机 loopback TCP router，留空表示只落盘。节点名和机器人 ID 只允许字母、数字、下划线、点和连字符。

未设置 `OPENEMBER_LOG_DIR` 时保持原有 spdlog sinks 行为；已设置时使用受管 JSONL 和结构化 topic，不重复写旧文件或发布旧 JSON。需要公共消息目标 `openember::msgs_cpp`。使用核心 Node 的程序首次建节点时自动初始化；其他程序调用 `logging::init()` 或使用默认 Logger。自定义 Logger 的显式等级仍生效。

```cpp
#include "openember/logging/log.hpp"
#include "openember/logging/scoped.hpp"
// 在 main 入口声明一次，覆盖正常返回和异常退出路径。
openember::logging::DeinitGuard logging_guard;
openember::logging::init("my_node");
LOG_I("ready");
// 原有 logger 名称作为同一节点文件中的模块标识。
openember::logging::default_logger().warn("device unavailable");
openember::logging::deinit();
// 进程入口也可声明 logging::DeinitGuard，自动覆盖正常返回及异常返回。
```

## 文件、实时消息与故障行为

文件位于 `<directory>/<robot_id>/<run_id>/`，运行摘要与保留规则见 [启动记录与日志会话](runtime-log-runs.md)：

- `<node>.jsonl`：该节点的结构化应用日志。
- `<node>.1.jsonl` 到 `<node>.3.jsonl`：默认滚动备份；同一 run 中节点重启继续滚动同一组文件；整套重启使用新目录。
- `<node>.lock`：单写者锁，不能通过删除锁文件解决活动写者冲突。

例如每节点文件最多约 8 MiB（2 MiB 活动文件和 3 份备份）。总量随节点数增长，**不是活动运行的磁盘硬配额**。单条正文最多 4096 字节，截断标记可查；文件目录 0700、文件 0600，拒绝跟随日志文件符号链接。

每条 JSONL 包含 schema_version（2）、ts_ms（Unix 毫秒）、robot_id、boot_id、run_id、proc（节点）、source_instance（本次启动）、sequence、pid、logger_name、lvl、msg、truncated。重启后的 session 不同，不能只凭 PID 或序号去重。应用日志必须通过 `Logger` / `LOG_*` 接口提交，不再区分 app/console 来源，也不记录 origin 字段。stdout/stderr 不采集、不解析、不包装入库；SDK 输出、Rust panic 和系统打印不会混入业务日志。

调用线程仅向有界内存队列尝试提交，工作线程写文件并发布公共 `log/v1/LogRecord` 到当前机器人作用域的 `/openember/log`。Header 携带来源会话、序号和时间，fields 携带 pid/truncated/boot_id/run_id。离线时本地文件仍写入，topic 失败最多每 2 秒尝试重建连接，不回放旧记录。

队列忙或满时允许丢弃，不反压控制循环；丢弃、写失败和发布失败分开计数。存储错误直接报告 stderr（节流），不能静默成功；应用可查询 `ManagedStatus()`，本地 Web 历史响应中的 writer 仅表示 Web 进程自己的写者状态，不代表所有节点。正常退出尝试排空；FlushManaged 等待有上限，**不承诺异常断电、SIGKILL 或磁盘故障下不丢日志**，不逐条 fsync。日志不可替代告警、控制反馈或审计存证。

统一 `Logger` 接口仍默认向终端输出（遵守等级和 `LoggerConfig.enable_stdout`），启动、就绪和错误可以直接在启动终端看到。终端显示与 JSONL/Link 使用同一次接口调用，不重新采集终端文本。

launch_manager 不重定向或采集子进程 stdout/stderr。原始输出仅保留在启动终端或服务管理器；日志自身存储故障的 stderr 提示也不会递归写回日志库。初始化/就绪/业务故障应显式调用统一日志接口。非零退出及异常信号由 launch_manager 通过日志接口单独记录 ERROR。

## 共用历史查询

`journal.hpp` 的 `QueryLogs(LogQuery)` 负责读取、机器人/节点/最低等级/关键词/时间筛选与游标分页，产品不再自己扫描或解析日志文件。Web 仅负责已有会话认证、HTTP 参数转换、展示和下载。历史读取查询 `<node>.jsonl` 及其轮换文件，按记录中的节点校验文件名；不支持 console 日志采集。旧 app/console 文件无需兼容，本轮部署停机后清空旧日志。公共实时消息仍通过 Link 发布；Web 浏览与自动更新均从持久化文件读取，不需要新增 HTTP 服务端口或 logger 服务。

OpenEmber Quadruped 接入：

- `GET /api/logs`：默认 100 条、最多 1000 条，最新在前，返回 next_cursor。
- `GET /api/logs/download`：相同筛选条件，最多 1000 条 JSONL；不是全量压缩归档。
- 参数 run（current 或具体 run_id，省略表示全部）、node、level、text、since/until（Unix 毫秒）、before（不透明游标）、limit。
- 已有 PAM 会话保护两个接口，不能通过请求指定磁盘路径。

默认单次最多扫描 16 MiB、每文件尾部最多 4 MiB、256 个文件、约 300 ms；返回 partial 明示截断/超时。游标只覆盖本次有界扫描的匹配范围，滚动删除、并发写入和时钟校准可能改变后续查询结果，不是快照或完整数据库检索。无效完整行跳过并计数，未写完的尾行忽略。通过启动记录提供按次数与总容量的清理目标；不提供数据库索引、压缩、动态控制、云上传或永久审计库。

早期 `services/logger` 按文本扫描 `.log` 并提供独立 HTTP，是旧原型；本产品不启动它。不要同时维护两条新历史查询链路。后续需要独立服务时，应复用核心查询库和公共消息，而不是在产品重新实现写盘和轮换。

## 验证

核心 logging_storage/failure/lock/levels 验证滚动保留、身份字段、筛选游标、异常路径和等级；launch 启动失败/依赖测试验证现有启动行为。产品 quadruped_web_logs 使用真实 writer、stdout/stderr 不入库、公共 LogRecord 与 Web 贯通，验证实时、历史、筛选、分页、下载和参数拒绝；不连接硬件。

2026-11-30 验证覆盖核心存储/轮换/筛选/退出回归及 Web 实时、历史、筛选、分页、下载、访问保护。新增真实中间件退出用例，原始 stdout/stderr 哨兵必须留在终端且不进入日志文件、实时流或历史结果；验证无 app 文件名前缀和 origin 字段，带点号与数字后缀的节点仍可正确筛选和读取轮换文件。实机验证使用 P05W（can2/can3）只读预览，不运行运控、不使能电机。

该设备当前目录为 `/home/latent/.local/state/openember/log/P05W_C0_HW1D0/`，目录 0700、文件 0600；旧启动配置和可执行文件位于该设备 `$HOME/.cache/openember/logging-rollback/20261130-211607/`。观察入口仍使用 `/tmp/openember-p05w-real-observe.pid`。部署保持原只读观察配置，不修改硬件、权限凭据或开机自启。

## 周期监测日志

`host_monitor` 在首次取得有效 CPU、内存和运行时间采样时以 INFO 记录资源摘要；CPU 使用率需要两次计数器采样，启动首帧不伪装成 0%。每 5 次采样的常规摘要改为 DEBUG，默认 INFO 部署不会反复记录。资源消息仍按原周期发布，首页实时数据不受影响。

采样字段失效或 `/host/resources` 发布失败时记录一次 WARN，故障持续期间不重复刷屏；失效字段变化时重新记录，恢复时记录 INFO。事件附带当前有效 CPU、内存和负载值，失效字段显示 unavailable。这里只跟踪采样与发布故障，尚未定义 CPU、内存高占用率告警阈值，也不把日志作为告警状态来源。

## 退出清理

日志工作线程先排空队列，再在该线程内销毁 Link 发布器和会话，最后退出线程；静态 Channel 析构仅发起停止并等待工作线程退出。使用进程级默认 Logger 的 main 在入口声明 `logging::DeinitGuard`，让普通 sinks 在主线程返回前释放；它也覆盖配置错误、help 和 catch 返回路径。不得等到主线程静态对象析构时才销毁 Zenoh 对象，否则主线程 Rust/Tokio 线程局部存储可能已销毁，正常停机也会 panic/abort。回归测试 `logging_shutdown` 使用真实中间件连接验证退出状态为 0，并确认末条日志已持久化。

不从原始 stdout/stderr 猜测错误等级；launch_manager 对非零退出或异常信号单独记录 ERROR，包括正常停止过程中发生的 SIGABRT。主动停止预期的 SIGTERM 不按崩溃处理。不生成 console 文件；历史查询也排除旧 console 来源。

2026-11-30 latent131 实机复验：已按用户要求停止写者后清空 OpenEmber 日志目录；新版仅创建 8 个 app 日志及对应锁，不创建 console 日志。8 个来源均有初始化记录。实测 launch_manager 和 7 个业务节点正常停止，退出码全部为 0，无 Zenoh panic；最终只读预览 7 节点 ready、16 轴反馈新鲜且确认失能、IMU 正常。通用 HI Mock 回归、12 项日志/Web/只读链路测试及 3 项启动管理回归通过。

## 启动诊断

`log queue full or busy; some records dropped` 表示日志队列在提交时满或锁忙，不表示节点启动失败；计数和 node 用于定位发生丢弃的节点。日志提交为非阻塞尝试，不能将该提示当作硬件或进程就绪判据。启动失败应查看终端 ERROR、对应节点 JSONL 及 launch_manager 的进程退出记录。

2026-12-01：新增按 run_id 归档、运行摘要、启动列表及 tar 导出，概念、状态判定、保留边界和接口以 [启动记录与日志会话](runtime-log-runs.md) 为准。上述历史实机路径下，新启动在 run_id 子目录写入；平铺旧文件不自动归入某次启动。

## 统一文件浏览与增量更新（2026-12-01）

`ReadLogUpdates(LogQuery, cursor)` 为通用库接口，无 HTTP、Web 或产品依赖。空 cursor 捕获当前可见 JSONL 文件最后的完整行边界，不返回旧记录，同时从保留文件发现节点名。调用者先捕获边界，再执行 QueryLogs，最后携带返回 cursor 接续读取；合并时按 `(run_id, node_name, source_instance, sequence)` 去重，避免首次查询和跟随之间的写入竞态。历史分页 before 与增量 cursor 是两种独立游标，不能混用。

位置使用运行 ID、文件设备号/inode、已消费字节数和上次观察大小，cursor 绑定机器人、运行、节点、等级、关键词及时间筛选。跟随不依赖日志时间戳，设备校时或迟到的旧时间记录也会被读取；客户端按 `(ts_ms, node_name, source_instance, sequence)` 倒序归并，与 QueryLogs 一致。同进程同毫秒由 sequence 排序，跨进程同毫秒仅为稳定顺序，不代表因果关系。

正常 rename 轮换保留 inode，继续读取旧文件并从新文件开头读取；未完成的尾行不推进位置。文件被截断则重读并返回 partial，已跟踪文件被清理/不再可见时也返回 partial；已清理内容不能恢复。inode 被复用或文件先截断再增长超过旧偏移的极端情况不保证检测，需重新查询/导出保留内容。

增量单次最多 128 个文件、cursor 最多 32 KiB；Web 设置每批 500 条、1 MiB/约 100 ms 的内容读取预算。有积压返回 has_more，客户端继续读取，轮询起点轮转以避免单个繁忙节点长期占用预算。空闲轮询只枚举并检查文件，不重扫文件正文；首次捕获边界会有界读取文件首尾。跟随不是永久审计订阅：文件清理、异常写盘、读取范围过宽及查询预算均可能使结果不完整，必须显示 partial。未配置存储或读取失败不能伪装为没有日志。

Web 单一视图每页 200 条、总计最多 5000 条，约 1 秒接续读取，有积压加快补取；加载更早或选择其他启动默认暂停。选区保护仅暂缓表格重绘，不停止节点写盘。移除 Web 的 Link 日志订阅、独立缓存、/api/logs/live 和 --log-connect；公共 LogRecord 协议及发布能力不变。JSONL 筛选下载仍最多 1000 条，整次启动 tar 导出直接读取保留文件，不受页面上限影响。

新增 logging_updates 回归覆盖完整行边界、旧时间戳、积压分页、空闲零正文读取、轮换、新节点、筛选绑定、截断、清理和错误游标；Web 回归覆盖认证、统一来源、自动更新与历史启动导出。
