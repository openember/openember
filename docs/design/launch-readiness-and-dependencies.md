# 进程依赖、就绪与关闭顺序

状态：Linux 原生 launch_manager 的第一版依赖编排。默认仍由 launch_manager 创建单个本机 Link router；普通服务作为 client 接入。它管理进程生命周期，产品状态和告警策略由独立产品模块负责。

## YAML 契约

```yaml
nodes:
  - name: motion
    command: ${openember.bin}/quadruped_motion_service
    args: [--connect, 'tcp/127.0.0.1:7547'] # 示例省略产品配置与凭据
    readiness: notify
    startup_timeout_ms: 30000
    shutdown_timeout_ms: 10000
    restart: on-failure
    restart_limit: 3
  - name: input
    command: ${openember.bin}/quadruped_motion_f710
    depends_on: [motion]
    readiness: notify
    startup_timeout_ms: 5000
```

runtime/v1 的 StartProcess 暂无依赖/就绪字段；重新启动已有配置节点时保留其原依赖、就绪与期限，不因旧版协议默认值丢失这些约束。改变拓扑需要更新 launch 配置。

`depends_on` 是进程名列表，顺序可与 YAML 声明顺序不同。重复进程名、重复依赖、缺失依赖与环在创建子进程前拒绝。依赖进程就绪后才启动消费者；依赖失效会停止其传递依赖的消费者，依赖恢复后重新创建消费者。消费者重新启动不恢复旧业务授权。

`stop_on_dependency_failure` 默认为 `true`。独立控制器可显式设为 `false`，在运行依赖失效时继续存活，自行停作业、报告降级或维护本地控制。这不取消启动时的依赖就绪门控，也不改变整套正常关闭的消费者先于提供者顺序；程序必须自己检测数据过期，不能继续使用旧目标。重新启动已有配置节点时保留该选项。

`force_kill_on_shutdown_timeout` 默认为 `true`；设为 `false` 时，超过关闭期限只报告等待，不强杀该进程，其仍存活的提供者也继续等待。需要确认物理停止的控制器应由产品显式选择此行为，并提供独立人工急停与停止进展。管理器无法保证进程崩溃、断电或外部强杀后的连续控制，操作系统服务也不能以另一个强杀期限抵消此约定。

`readiness: process` 是兼容默认值，只表示 fork 创建成功，不保证 exec 或应用初始化成功。需要可靠启动门控的程序必须使用 `notify`，并在真正可提供接口时通知。`startup_timeout_ms` 在 notify 模式下是就绪期限，必须大于零；超时、通道提前关闭或非法通知触发停止，并按重启策略处理。心跳监督仍单独由 `heartbeat_timeout_ms` 开启，设为 0 不要求心跳。

应用使用 `<openember/launch.hpp>` 的 `openember::launch::NotifyReady()`。launch 在 exec 前通过环境变量 `OPENEMBER_READY_FD` 传入独立 socket；应用完成模型、配置和端点注册后调用一次，然后进入正常事件循环。独立启动时没有该变量，函数直接成功。通知是一次性初始化完成，不是持续业务可用性，也不代表硬件已使能。子进程不能自己修改监督器的进程表。

关闭时先向没有存活消费者的进程发送 SIGTERM，等待退出或超过其 shutdown_timeout_ms 后 SIGKILL，再停止其提供者。不同独立分支可以并行退出。程序故障后的依赖失效路径优先停止所有消费者，但已经崩溃的提供者无法再执行有序关闭；本地执行器保护必须继续独立工作。

每个托管节点在 exec 前进入独立进程组，终端 Ctrl+C 仅先通知前台的 launch_manager，由它执行依赖逆序停止；不能让终端 SIGINT 同时结束控制器和它仍需要的硬件提供者。节点仍由管理器按 PID 发送 SIGTERM/超时 SIGKILL。组隔离失败时子进程在 exec 前失败退出；组隔离不代表应用已就绪。

对需要维持物理支撑、异常退出时可能等待人工承托的控制器，可显式设置 `force_kill_on_shutdown_timeout: false`（默认 true）。仅在正常整套关闭或显式停止时，超过关闭期限后记录一次警告，继续等待该进程退出，并保留其存活的依赖；不会因该期限发送 SIGKILL。readiness/心跳失败、提供者故障等异常监督仍保留强制终止机制。应用须自行维护本地保护、明确报告等待原因并保留独立急停；此选项不保证进程崩溃、OS 强杀或供电失效时能继续控制。runtime/v1 重新启动已有配置节点时也保留此选择。

失败重启使用 100、200、400 毫秒递增、最高 5 秒的退避；restart_limit 是进程整个监督生命周期内的重试次数，0 保留无限重试语义。依赖暂不可用导致的停启不消耗消费者的失败重试次数。显式 StopProcess 停止的目标不会自动重启；显式重新启动目标后，其仍被期望运行的消费者可以重新启动。整套退出期间不重启任何进程。

## 路径和变量

支持 `${openember.bin}`、`${launch.dir}` 和 `${env:NAME}`。前者为监督器可执行文件所在目录，launch.dir 为配置文件目录，环境变量必须已经设置且非空。展开用于 executable、args、working_directory 和子进程 env 的值，不经过 shell；`$HOME`、`~`、命令替换不会自动解释。相对资源路径优先配合显式 working_directory。

## 限制与验证

本版监督直接子进程，尚未建立 cgroup/进程组级隔离；被管理应用不应自行 daemonize。就绪通知不替代 health_monitor，也不保证持续的 RPC、设备和模型健康。只有显式配置为 notify 的节点具备应用级就绪门控，现有默认 launch 保持兼容。

`test/launch_dependencies.py` 使用独立回环端口、PID 文件和 Python 子进程验证乱序依赖、延迟就绪、提供者崩溃与下游重建、就绪超时、反向关闭及非法依赖图；向管理器整个前台进程组发送 SIGINT，验证子节点未直接收到中断、消费者完成退出后提供者才开始停止。不访问设备。已有 runtime_regression.py 的 supervision 用例继续验证旧配置兼容。

## 进程列表与运行状态快照

launch_manager 每约 200 ms 经 Link 发布 `/runtime/process/state`，类型为 `openember.msgs.runtime.v1.ProcessStateSnapshot`。每条消息完整替换前一条列表，包括配置中等待依赖、启动失败、已经退出的进程，以及通过运行时接口添加的受管理进程；消费者无需读取 launch.yaml，也不依赖订阅初始事件。现有 `/runtime/process/events` 保留为变化事件，不能代替完整列表。

快照包含 manager_session、管理器 PID、online、stale_after_ms（当前 2000 ms）以及完整进程列表。manager_session 在监督器每次启动时改变，header.source_instance 与之相同，sequence 在该会话内递增。正常关闭在停止子进程后尽力发布 online=false；断电或崩溃需由消费者根据本地到达时间和进展时间判定过期，过期后不能继续把旧的 running 显示为当前运行状态。

ProcessInfo 增加 ready、desired_running、depends_on、restart_count、restart_policy、restart_limit、readiness_notify 与心跳监督信息。ready 需结合 readiness_notify 理解：notify 表示应用发送就绪通知，process 模式仅确认进程创建。restart_count 为该监督器会话内已安排的自动失败重试次数；restart_limit=0 表示不限次数，依赖回收和恢复不增加该计数。heartbeat_timeout_ms=0 表示未启用心跳监督；heartbeat_received=false 时 age 无意义。退出后的 process_id 为 0，退出码和说明保留至下一次启动。快照不发布命令参数、环境变量或凭据。

管理器本身以快照的 manager_process_id 单列，不作为自己的受管理子进程。进程状态不等同于逻辑节点注册或业务健康，整机健康仍由对应状态与告警机制表达。快照构建和进程变更均在监督器所属线程执行。
