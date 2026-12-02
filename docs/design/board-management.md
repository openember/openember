# 主板资源与维护

主板资源是可裁剪的通用 Linux 服务，不依赖四足型号、PMU 协议或运控。`services/board_manager` 独占持有产品声明的 GPIO，采集串口占用、USB 和本地磁盘，使用公共 `board/v1` 消息。产品提供 `board.yaml`，Web/CLI 使用 Link；HTTP 不打开串口、申请 GPIO 或执行系统枚举。

## 产品声明与启动

`OPENEMBER_SERVICE_BOARD_MANAGER` 选择构建。服务参数为 `--config FILE --robot ID --connect tcp/127.0.0.1:PORT`，可指定 `--host-id` 与 `--token-file`。没有内置引脚或型号回退。配置 schema 1，包含 `board_id`、`gpio`、`serial`；GPIO 声明 id、label、绝对 chip 路径、line、active_high 和显式 default_on。重复 id 或物理引脚被拒绝。

服务启动时一次申请每根 GPIO，并在申请时原子设置配置初值；不保存上次操作。依赖 GPIO 供电的设备应依赖 board_manager 的启动就绪。初始化失败的引脚显示不可用，不抢夺其他 owner，不通过杀进程恢复占用。单引脚失败不使整个服务退出，设备是否必需由产品自检决定。准备就绪表示各引脚初始化已尝试，不代表全部外设健康。

正常操作不释放或重新申请任何其他引脚；网页刷新、关闭、登录和退出不影响电平。服务结束时释放句柄，不主动向各路写关闭值。进程退出之后的电平由内核、设备树和电路决定，不能承诺在 owner 不存在时仍保持软件控制；整机停机由产品流程处理。

## 观测与控制

- `/board/state`：`BoardStateSnapshot`，标识 robot、host、board、source_instance、sequence 与过期界限。各分区有各自采集时间、有效性和错误。缺失/失败不编码为正常零值。GPIO 显示实际句柄回读，初值不是观测，电平回读也不等于测得外设电压。
- `/board/rpc`：`BoardRequest` / `BoardReply`，操作 status、refresh、set_gpio。维护操作需要本地私有凭据、服务实例、请求 ID、期限和操作人员。服务按请求 ID 返回近期相同请求结果，冲突内容拒绝；未知写结果不自动重试。参数只接受配置中的逻辑 id，不接受浏览器指定 GPIO 路径或 shell 命令。
- status 返回缓存；refresh 异步标记指定分区待采集。默认约 5 秒采集一次，GPIO 写入后即时回读。局部失败不会阻塞其他分区的 HTTP 展示。服务不授予运动许可，不根据主板采集异常自动停止机器人。
- 串口仅 stat/access 和扫描 `/proc/*/fd`，不打开端口或改 termios。占用者不可见、进程列表达到界限时标记 users_complete=false，不能宣称端口空闲。访问权限以服务用户身份观测。
- USB 读取 sysfs。磁盘使用固定 argv 的 lsblk 和 `df --local`，限制执行时间和输出量，无 shell 参数拼接；不探测 NFS 用量，不提供挂载、格式化或写盘操作。

本地 RPC 凭据由同 UID 服务自动以 0600 保存，默认 `~/.config/openember/board/control.token`。浏览器不接触此凭据。Link 访问的信任边界是持有该文件的本机服务进程；Web 登录角色是另一层权限，不能把浏览器传来的角色或 actor 当作认证依据。

## 通用角色与产品策略

核心 `openember/access.hpp` 提供 Linux 组成员识别、User/Maintainer 两种角色和本机服务凭据辅助。PAM 登录和页面路由仍由 Web 应用负责。root、未知用户和不存在的分组不能被推断为运维角色。

四足产品选择仅限制主板页及全部主板接口，其他页面沿用既有权限。默认运维组为 `openember-maintainers`，允许 `--maintainer-group` 指定。Linux 组不增加 sudo 能力，也不自动绕过既有登录账号准入规则。角色在后台登录验证时取得并保存在服务端会话中；组成员变更在重新登录后生效，需立即撤销已有会话时重启 Web 或退出对应账号。

GPIO 不检查整机运行模式、失能状态或运动租约，不自动切换机器人状态。操作流程由运维人员保证；开启网页本身不会初始化或重放控制。审计日志记录 actor、request_id、通道、目标和结果，不记录凭据。
