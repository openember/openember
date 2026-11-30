# 启动记录与日志会话

OpenEmber 将日志按整套程序的一次运行组织。通用存储、查询、运行摘要、保留策略和导出在 `components/logging`，启动边界由 `system/launch_manager` 管理；产品 Web 负责认证和界面，不自行推断会话或解析终端输出。

## 三种标识

| 字段 | 表示什么 | 生成者与生命周期 |
|---|---|---|
| `boot_id` | 当前 Linux 内核的一次启动 | 从 `/proc/sys/kernel/random/boot_id` 读取；重启操作系统后改变，重启 OpenEmber 不改变 |
| `run_id` | OpenEmber 整套程序的一次启动 | launch_manager 每次启动生成随机唯一 ID，并通过 `OPENEMBER_LOG_RUN` 传给所有受管节点；节点自动或手动重启仍沿用原 run_id |
| `source_instance` | 某个日志来源进程的一次运行 | 日志库在进程内生成；同一进程内不同 Logger 共用，进程重启后改变 |

日志仍以 `robot_id` 隔离设备，以 `proc` / LogRecord Header.source_node 标识节点。PID 可以复用，日志 sequence 在进程重启后重新计数，因此不能代替 source_instance。单靠时间范围也不能准确识别一次启动。

例如同一次 Linux 开机中，启动 OpenEmber 得到 run-A，电机节点实例为 instance-1；电机节点异常重启后变成 instance-2，两次实例的日志都属于 run-A。停止整套程序再启动得到 run-B，boot_id 保持不变。设备重启后 boot_id 改变，再启动 OpenEmber 又会得到新的 run_id。

不经 launch_manager 单独启动、但启用了 managed logging 的程序，日志库为本进程生成独立 run_id 并建立 standalone 摘要；这不把独立运行的多个程序自动合成一套运行。库不能知道 standalone 进程的真实退出码，不自动宣称它正常结束。

## 创建与结束

launch_manager 取得启动锁、解析有效配置后，在初始化日志与启动节点前创建 run_id 和运行摘要。它的首条启动日志与全部子节点日志使用同一 run_id；`ProcessStateSnapshot.manager_session` 也使用这个标识。动态启动的受管节点同样继承。节点不能通过 launch 环境覆盖共享的 run_id。

运行摘要 `run.json` 包含：

- robot_id、boot_id、run_id；
- 持久化的启动序号 ordinal，以及启动/结束时间；
- launch 文件路径和 OpenEmber 版本，不复制可能含敏感内容的环境变量或配置正文；
- 管理进程 PID 与内核进程启动计数，防止 PID 复用造成误判；
- 管理进程退出码、已知退出说明、已观测的节点异常事件数量。

ordinal 用于启动列表排序，不依赖可能被 NTP/RTC 修正的墙上时间；run_id 本身用于唯一关联，不从 ID 推导时间。摘要通过同目录临时文件与 rename 更新，读取者不会看到半条 JSON；不承诺突然断电后的持久化成功。

| 显示状态 | 判定 |
|---|---|
| 运行中 | 摘要尚未结束，boot_id、管理进程 PID 及启动计数仍匹配 |
| 正常停止 | 管理进程完成停止流程，并成功写入退出码 0 的结束摘要 |
| 异常退出 | 管理进程捕获到失败，并成功写入非零退出码的结束摘要 |
| 结束未确认 | 没有结束摘要，原管理进程也已不在对应的运行周期中；包括进程被强杀、设备断电或结束摘要写入失败等可能性 |

节点异常单独显示为“有节点异常”。管理进程正常停止不代表期间没有节点崩溃或启动失败。反之，没有结束摘要也不能直接推断为程序崩溃，更不能编造断电原因。已知的节点退出码和信号仍由 launch_manager 写入节点日志；SIGABRT 等异常停机也应计入异常事件。

启动锁冲突、无法解析 launch 或无法建立运行摘要时，错误在终端显示。此时不能可靠确定完整日志配置，不强行创建一个冒充正常运行的记录。

## 文件与保留策略

```text
<directory>/<robot_id>/
├── runs.sequence                # 持久启动序号
├── runs.lock                    # 序号分配锁
└── <run_id>/
    ├── run.json                 # 运行摘要
    ├── manager.lock             # 摘要单写者锁
    ├── retain.lock              # 活动写者/导出的保留租约
    ├── launch_manager.jsonl
    ├── launch_manager.lock
    ├── device_manager.jsonl
    ├── device_manager.1.jsonl
    └── ...
```

每个节点继续保留独立 JSONL 和滚动备份，只有外层按 run_id 分目录；同一 run 中节点重启追加到原节点文件。每条记录的 schema_version 为 2，包含 boot_id、run_id 和 source_instance。公共 `log/v1/LogRecord` 的 Header.source_instance 保留节点实例语义，fields 新增 boot_id 和 run_id，不复用 Header 表示整套运行。

```yaml
runtime:
  logging:
    directory: ${env:OPENEMBER_LOG_DIR}
    level: info
    rotate_mb: 2
    backups: 3
    max_runs: 20
    max_total_mb: 256
```

默认最多保留 20 次运行、合计 256 MiB；每节点文件上限仍为 2 MiB、3 个备份。max_runs 范围 1–512，max_total_mb 范围 16–4096。新运行建立时，按启动序号从旧到新清理已结束或结束未确认的记录。活跃管理进程、仍有写者的目录、正在导出的目录都跳过；因此上限是清理目标，不能作为活动运行的磁盘硬配额。大而持续的当前运行仍受每节点滚动限制。

单节点轮换可能删除某次启动最早的日志，非阻塞提交也可能丢弃记录。启动摘要仍保留，不把“有摘要”理解为“日志完整”。旧版平铺目录中的记录缺少共享 run_id，不按时间猜测归属，也不自动混入新的启动记录查询；本轮无需迁移旧日志。

## 查询与 Web

核心 API：`ListRuns`、`QueryLogs(LogQuery.run_id)`、`RunRecorder`、`PruneRuns`、`ExportRun`。默认无 run_id 的 QueryLogs 在仍保留的运行中查询，原有扫描预算、等级、节点、关键词、时间和游标限制继续有效。

产品接口需要已有登录会话：

- `GET /api/logs/runs`：返回启动记录、current_run_id 和列表是否不完整。
- `GET /api/logs?run=current`：查询 Web 所属的本次运行；run 也可指定具体 ID，省略则查询全部保留运行。
- `GET /api/logs/updates?run=current&node=...`：基于文件位置的增量读取，初次捕获边界，后续传回 cursor；与查询使用同一持久化来源。
- `GET /api/logs/download?run=...`：有限下载筛选结果，仍最多 1000 条，返回是否达到边界。

Web 的“启动记录”默认选择“本次启动”，可按时间切换其他启动，历史选项仅显示开始时间与状态，并与原有节点/等级/关键词/时间筛选组合。单一日志视图默认自动更新本次运行；选择以前的启动默认暂停更新，可手动继续。页面最多保留 5000 条，时间显示到毫秒，加载更早会暂停更新。节点实例 ID 放在日志来源提示中，不要求用户选择它。

## 导出整次启动

`GET /api/logs/export?run=<ID>&start=1` 异步准备 tar 包；返回 202 时按相同 run、去掉 start 继续查询，准备完毕后返回附件。每个 Web 进程同时只准备一个包，具体文件复制在工作线程，避免长导出阻塞控制台 HTTP 事件循环。

导出包包含运行摘要、所有保留的节点 JSONL/备份，以及 `export.json` 的导出时间、实际文件列表、字节数和范围说明；不包含锁文件，不从配置中收集凭据或环境。它直接流式复制保留文件，不复用最多 1000 条的交互查询，因此不会在 1000 条处悄悄截断。

正在运行时按打开文件时的大小读取快照，去掉尚未写完的尾行。export.json 明确使用 `retained-files-snapshot` 范围，并且不保证包含启动全过程；运行中产生的新日志不在该次快照内。已经轮换删除、丢弃或没写入磁盘的记录不能凭导出恢复。

默认导出上限 512 MiB、512 个文件、约 15 秒准备预算；达到限制返回错误，不伪装为成功的完整包。下载包为私有临时文件，交给 HTTP 传输后移除。设备突然断电前尚未落盘的最后错误，仍可能需要结合系统 journal 或 core dump 排查，本日志库不会自动采集 console 输出。


## 验证记录（2026-12-01）

本地回归覆盖存储轮换、节点来源身份、真实 Link 退出、运行摘要、异常结束未确认、节点异常自动重启、共享 run_id、当前/上次筛选、认证保护、保留次数与字节数、活动租约保护及 tar 导出。1250 条记录的归档用例证明导出不受 1000 条交互查询上限影响。

浏览器验证本次/上次/全部启动切换、即时筛选、下载、light/dark 和 390 px 窄屏，无脚本错误。

latent131 做了两轮标准被动预览：每轮 7 个服务 ready、8 个日志来源，IMU 新鲜；两轮 boot_id 相同、run_id 不同，第二轮可查询和导出第一轮日志，摘要均正常停止、退出码 0。未启用零参数查询、运动输出或电机使能，验证结束后全部测试进程已停止。
