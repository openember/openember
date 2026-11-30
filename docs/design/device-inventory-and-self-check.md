# 本机设备清单、启动自检与功能就绪

日期：2026-11-30。状态：方案已确认，本机只读首阶段已实现；实施契约见第 8 节。本文记录本机设备管理与 RobotsBoard 硬件档案的对接方向；字段和消息为设计要求，尚未成为可直接加载的配置或已实现的 API。实施进度以第 8 节为准；设备设置与控制权限不变。

## 1. 目标和已有基础

不同产品、不同实物机器安装的硬件可能不同。系统应依据显式清单启动硬件 owner，在有限时间内检查预期设备，并持续报告可用性。可选模块未安装或故障时，基础管理服务仍可启动；依赖该模块的功能按实际证据开放。

复用现有 `system/device_manager`，不另建一套并行设备管理服务。通用设备清单、检查状态和查询属于 OpenEmber；机型硬件组合、安装参数和业务依赖留在产品工程，不放入底层 `core`。

代码核对基线：

- `system/device_manager/main.cpp` 已聚合 `/devices/*/info`、`/devices/*/state` 并提供 `/devices/query`，仍包含 `runtime_demo` 演示设备；尚无完整清单加载、消息过期/倒序处理和启动自检结论。
- `services/hardware_interface` 已支持 endpoint 的 `enabled`、`critical` 及设备状态发布。当前 `critical` 主要决定 HI 启动失败或运行错误是否终止该进程，不代表产品必装要求。所有 endpoint 均启动失败时，即使均非 critical，当前 HI 也会启动失败。
- `launch_manager` 已管理进程就绪、依赖和监督；进程 ready 不证明硬件、样本或业务功能可用。
- `health_monitor` 提供节点与诊断聚合；整机状态基础见 [system_state](system-state-manager.md)，当前聚合状态不等于已经实施全局控制策略。

## 2. 清单的三个维度

| 维度 | 含义 | 示例 |
| --- | --- | --- |
| 产品要求 | 型号/变体是否要求安装该位置的部件 | IMU 必装，UWB 选装 |
| 实际安装 | 这台机器是否预期装有该模块 | A 机器装有 UWB，B 机器未安装 |
| 功能依赖 | 某项功能就绪需要哪些设备及有效性条件 | 行走依赖 IMU；定位跟随依赖 UWB |

三个维度独立表达，不用一个 `required` 或 `critical` 混合推断。RobotsBoard 的 `required` 是产品必装约束，不能直接解释成故障后退出整个本机系统。

- 未安装的可选模块属于正常配置，显示“未安装”，不启动对应硬件 owner，不等待其测量，不累计设备故障。
- 已安装的可选模块仍要检查；失联或异常必须可见，但不阻塞无关功能和管理服务。
- 必装模块未安装属于配置/装配不完整；已安装但失效属于运行异常。两者都应保留明确原因。
- 必需设备检查失败时保留 Web、网络、日志、设备管理等诊断入口，阻止依赖它的业务进入就绪。基础服务自身不可用时如实报告，不能承诺任何条件下都能提供 Web。
- 台架和装配机器人采用明确的部署用途；不能仅为让台架通过检查而悄悄改写正式产品必装规则。

## 3. 型号配置与单机配置

采用“型号默认配置＋显式单机覆盖”，启动时解析为一份有效设备清单：

```text
产品型号/变体默认配置 ─┐
                     ├─ 有效设备清单 ─┬─ launch 进程计划
单机安装与部署配置 ───┘                ├─ HI owner 参数
                                      └─ device_manager 预期设备与检查规则
```

优先演进产品现有 `device.yaml`。UWB、关节等已有独立配置可继续被引用，不要求把全部驱动参数复制到单个文件。清单是安装事实与启停选择的共同来源，不在 launch、HI、Web 各维护一份 UWB 开关。

首版需要表达的内容如下；最终 YAML 字段名、版本及兼容迁移在实施时确定，本文不提前分配 schema 版本。

| 内容 | 约束 |
| --- | --- |
| 型号/变体、单机 SN、配置修订 | 型号不能代替单机身份；现有通信 robot_id 的迁移映射须明确 |
| 稳定 module_id 与 endpoint_id 映射 | module_id 表示安装位置，换件不变；SN 表示实物；映射显式且唯一 |
| 必装要求、实际安装、管理启用 | 不把 `enabled=false` 当作“必装设备已通过”；必装设备被禁用时报告不可用原因 |
| owner/驱动配置引用 | 明确型号、协议、连接路径、安装方向；复用既有配置，不按串口名称猜协议 |
| 检查条件与期限 | 每模块声明首次检查期限、状态/样本新鲜度及所需能力 |
| 功能依赖 | 产品定义功能所需的设备、检查条件；通用框架提供表达和计算基础 |

合并规则必须确定且可校验：拒绝重复 ID、未知引用、非法类型、资源冲突和不允许覆盖的产品约束；不靠通用深合并悄悄替换清单项。配置错误时报告错误并保留可运行的维护入口，不用猜测配置或虚构设备来开放业务。

单机配置采用持久路径，首版离线本地加载，不要求云在线。当前台架 `~/.config/openember/preview/<model>/` 仅是现有预览惯例，不直接成为所有产品或生产实例的最终存储契约。

## 4. 模块职责和启动流程

| 模块 | 职责 |
| --- | --- |
| launch_manager | 根据已解析清单管理进程拓扑、就绪和存活；不解释测量质量，不直接访问硬件 |
| 硬件 owner / HI | 独占设备，执行协议查询和只读检查，发布实际状态、样本有效性及诊断 |
| device_manager | 对照预期清单汇总安装、检查和持续可用性，报告未上报设备，提供查询/快照 |
| health_monitor | 消费设备和节点证据，聚合健康，不另维护一份硬件安装清单 |
| 产品管理程序 | 按依赖判定功能就绪，执行产品策略；保留现有运控和 HI 的本地保护 |
| Web / 云适配器 | 消费同一状态，展示清单、原因和检查结果，不二次打开串口或 CAN |

启动顺序：

1. 加载和校验有效清单、单机身份及配置引用，生成进程计划。
2. 启动 Link、管理服务和实际安装模块的 owner；检查只经由 owner 执行。
3. device_manager 对所有预期模块建立“待检查”项，按模块期限等待证据，不只收集已经成功注册的设备。
4. 汇总“通过、受限、失败或尚无充分证据”及原因，产品据此决定功能就绪；可选模块不会无限阻塞全套启动。
5. 启动完成后继续监测掉线、过期与恢复，查询返回当前结论和时间信息。

管理服务自身 ready 表示它能接收/查询，不能等待所有硬件通过后才 ready，避免 owner、管理服务和产品节点互相等待。缺失/失效的可选进程应保持可诊断，不能通过隐藏进程失败来假装设备正常。现有 HI 的“全部 endpoint 失败即退出”及 launch 依赖失败传播，需要在落地时一起验证。

## 5. 检查证据与持续状态

检查至少区分：安装/禁用事实、owner 存活、连接/协议通信、领域数据有效性。对 UI 可映射为未安装、已禁用、检查中、可用、等待测量、数据过期、故障等展示，不要求把这些维度压成一个万能枚举。

- IMU：串口存在不够，需要有效、新鲜的样本；姿态与其他通道的有效性按能力分开判断。
- 电机：只读反馈检查通信、状态与覆盖情况；启动自检不使能、不运动、不自动标零或改参数。不同协议是否允许查询、查询频率和副作用由 owner 明确约束。
- UWB：anchor 协议通信可用，与 tag 测距/位置有效分开判断。状态帧可证明部分通信能力，不能证明定位有效；无 tag 时显示“等待目标”，不直接报 anchor 故障，也不开放定位跟随。串口存在或 USB 枚举本身不证明 anchor 已响应。
- GNSS：接收器通信正常不等于已有有效定位；无 fix 可以是等待条件，相关导航功能仍未就绪。

状态使用接收方单调时间计算期限。分别保留“距上次接收”“距上次有效更新”，避免 owner 重发旧快照把采集失败掩盖掉。需要唯一 owner 会话、序号/进展证据及重启识别，拒绝倒序、重复和旧会话回放；缺失或过期的证据不能沿用上一次正常结论。实施时评估扩展现有 DeviceInfo/DeviceState 和查询/聚合快照，公共消息进入 `openember-msgs`，不将设计字段伪装成现有 wire 契约。

运行故障与恢复继续由 owner 和产品已有状态机处理。设备管理先报告，不直接输出电机命令或因任意可选故障停掉全套系统；恢复采集不自动恢复旧许可、重新使能或重放控制命令。设备恢复后的稳定判定按领域定义，计数回退不能通过放宽新鲜度解决。

## 6. RobotsBoard 对接

本次只读核对 `RobotsBoard/robotsboard-cloud` 的 `backend/app/schemas/rsl.py`、`backend/app/services/robot_config.py`、`backend/app/api/routes/robot_config.py`，以及其《硬件配置、维修变更与本机同步》文档。云平台部署/上线和真实样机同步不属于本次验证。

现有契约可复用：

- RSL hardware module 已定义 `id`、`type`、`required`、`assembly.allowed_skus`、能力及扩展信息。
- 单机硬件档案按 module_id 关联已安装部件，包含 SKU、SN、硬件/登记固件版本。
- 后端已实现硬件档案、配置修订、导出和同步结果接口。导出为 `{payload, content_hash}`，包含 robot_sn、型号/变体、模块及 config_revision；未安装可选件为 `component=null`，必装缺件禁止正式提交。

云端声明与实际在线检测独立：配置保存或文件读回成功不等于硬件自检通过，登记固件版本也不等于实时读出版本。保持云端原始导出与哈希格式，通过适配器建立 module_id、endpoint 和本机驱动配置的映射，不在本机复制整套 RSL 资产管理引擎。

未来同步按云端既有 SN、schema、revision、content_hash 契约验证，原子保存并读回确认；读回确认和设备检查报告分别记录。不通过临时覆盖掩盖实物与档案不一致，也不让云端断连阻止本机使用已确认有效配置。首版只预留映射，不实现远程批量下发、云端控制或新授权流程。

## 7. 实施阶段与验收

### 第一阶段：本机闭环

- 整理清单、配置覆盖和版本迁移，移除生产设备管理中的演示设备。
- 完善 device_manager 的预期项、超时、会话/进展判断及设备查询；接入真实 owner 的状态证据。
- 按清单生成/选择 launch 拓扑，验证可选 owner 缺失或失败不阻塞无关服务。
- 产品实现功能依赖判定，Web 展示安装事实、检查结果及原因；首页现有消息流年龄继续保留，与硬件清单关联而非直接等同。
- 预留 RobotsBoard module_id、SN 和修订映射，不要求云在线，不顺带实现设置、升级或硬件自动识别。

### 第二阶段：恢复与云端适配

按硬件领域实现有界采集恢复和稳定确认，覆盖 UWB 设备计数回退、串口断连及 PMU 运行中失败。之后接入 RobotsBoard 配置导入/读回确认、自检结果上报；各项单独验证，不以清单上线宣称恢复已完成。

### 必须覆盖的验收场景

1. 未安装 UWB：不启动其 owner、不报缺件故障，其他模块和 Web 正常。
2. 已安装 UWB 但串口不存在/协议不响应：显示失败和原因，无关功能仍可用，跟随不可用。
3. anchor 通信正常而没有 tag：等待目标；获得有效测量后才能更新相关功能就绪。
4. 必装 IMU 缺失或姿态过期：业务不就绪，管理入口保留；无自动使能或运动。
5. owner 心跳正常但测量停滞、持续重发旧值：正确标记采集异常，不刷新有效更新年龄。
6. owner 重启、设备计数回退、迟到旧消息：会话判定正确，不把旧正常状态带入新会话。
7. 可选 owner 启动失败、所有可选 endpoint 均失败、运行中掉线：启动/依赖行为和报告一致，无无限等待。
8. 清单 ID/引用/资源冲突及非法覆盖：明确失败，不猜协议、不回退到模拟数据。
9. 无云连接仍能使用本地有效配置；未来同步拒绝身份/哈希/修订冲突，读回成功与自检通过分别验证。

产品实施约束见 [四足设备清单与自检](../../../openember-quadruped/docs/device-inventory-and-self-check.md)。

## 8. 首阶段实现契约（2026-11-30）

本机清单与只读检查首阶段已落地：`components/device_inventory` 提供独立于 Link 的 YAML 解析和状态计算；`system/device_manager` 复用该组件提供 Link 服务；launch 复用同一解析器选择进程。前文恢复与云端适配仍是后续阶段。检查结果仅表达观测就绪，不是控制许可；没有新增自动使能、停机或运动授权来源。

### 文件与启动

本机清单使用独立的 `schema_version: 1`，通过引用现有驱动配置演进，不把新字段塞进旧 HI schema。这是本机运行清单，不是 RobotsBoard 导出 envelope，不能混用版本和哈希。示意：

```yaml
schema_version: 1
robot_id: EXAMPLE_DEVICE
model: EXAMPLE_MODEL
purpose: observation
modules:
  uwb:
    name: UWB anchor
    endpoint_id: uwb0
    owner: uwb_hardware_interface
    required: false
    installed: false
    enabled: true
    config: ${env:UWB_DEVICE_CONFIG}
    device_key: uwb0
    check:
      startup_timeout_ms: 5000
      state_stale_ms: 3500
      sample_stale_ms: 1500
      allow_waiting: true
features:
  uwb_observation: [uwb]
```

`module_id` 为 modules 的键。root 还可提供 `robot_sn` 和 `config_revision`；未知 SN 留空，不从型号或主机名伪造。单机覆盖必须匹配 schema_version、robot_id、model；只允许修改 SN、配置修订，以及已有模块的 installed/enabled。必装要求、owner、endpoint、期限和功能依赖不可被覆盖。单机驱动参数继续放在独立设备配置中，通过清单的 config 引用或该路径的环境变量选择，不实施通用深合并。

路径相对于清单目录，支持 `${env:NAME}`；未安装/禁用模块的路径不展开、不检查设备文件。已启用模块的配置文件须可读取，设置 device_key 时检查 robot_id、唯一设备键、enabled 及串口资源冲突（按规范化路径和现有符号链接比较）。关节等非 devices schema 的文件不指定 device_key，由其 owner 继续做拓扑/协议校验；本通用解析器尚不解释 CAN 内部地址。模块、功能最多各 64 项，期限为 100..60000 ms。未知/重复字段、ID/引用冲突及不允许的覆盖拒绝加载。

launch 中声明：

```yaml
runtime:
  robot_id: EXAMPLE_DEVICE
  device_inventory: inventory.yaml
  device_inventory_override: instance.yaml  # 可省略
nodes:
  - name: device_manager
    command: ${openember.bin}/device_manager
    inventory_manager: true
    args: [--connect, 'tcp/127.0.0.1:7447']
    readiness: notify
  - name: uwb_hardware_interface
    device_module: uwb
    command: ${openember.bin}/openember_hardware_interface
    args: [--config, '${device.config}', --name, uwb_hardware_interface,
           --connect, 'tcp/127.0.0.1:7447']
    readiness: notify
```

inventory_manager 的配置参数由 launch 从 runtime 注入，不能再手填另一份 --config/--override。device_module 要匹配模块 owner；未安装或禁用时，在解析该节点命令/环境前跳过；`${device.config}` 引用同一有效清单中的路径。依赖被裁掉的节点仍是无效 DAG，不能将业务必需依赖静默删除。活动模块必须有对应 owner 节点。generic HI 新增 `--name`，每次启动生成独立 instance_id。

可直接只读预检，不连接 Link 或打开设备：

```bash
device_manager --config inventory.yaml --override instance.yaml --check-config
```

结构/配置引用错误会拒绝 launch，不自动猜配置或启动硬件；这种启动前配置错误目前需要离线修正，不会自动构造另一套维护拓扑。已启动后的硬件打开失败、协议故障或数据停滞则在原管理拓扑中暴露，不因可选 owner 失败退出无关进程。

### 消息与检查语义

公共 `device/v1` 契约能力升为 2，保持 DeviceState 原 1..7 字段和 DeviceQueryResponse 原 1..4 字段编号不变。新增 owner 启动时间、样本序号/年龄/有效性、通信年龄/有效性和 observation_status_known；旧 owner 没有这些证据时，不据“在线”判为观测就绪。

- 发布 `/devices/inventory`：DeviceInventorySnapshot，默认每秒更新、3500 ms 失效，包含完整预期清单、原因及各功能 observation_ready/blocked_by。
- `/devices/query` 保留原查询类型，response 新增 inventory；设备列表含尚未上报的配置设备，states 是管理器计算的当前视图，不能重新发布为原 owner 的状态消息。
- 发布 `/diagnostics/device_manager` 供健康聚合消费，并报告管理节点信息和心跳。
- 检查状态为 checking、available、waiting、missing、not_installed、disabled、stale、fault。required_devices_ready 和功能就绪均不授予控制权；initial_check_complete 表示当前清单没有仍处于 checking 的项，不表示全部通过。

Registry 用接收方单调时间计算状态年龄和采样进展。新增发布序号但样本序号不变，不刷新有效进展；owner 提供的源样本年龄会计入结论。每模块保留最多 32 个退役 owner 会话，拒绝旧会话和倒序/重复发布。新会话需要递增的 owner_start_time_unix_ns；若主机时间倒退导致不能确认新旧，保持非就绪并要求排查，而不静默接受回放。

IMU、UWB、四足 PMU 和关节总成已接入证据字段。UWB 通过驱动可选诊断接口的有效协议帧计数证明通信，心跳不证明距离有效；曾有有效测量却停止推进时显示 stale，不能退回 waiting 掩盖故障。HI 的设备状态与 endpoint 诊断按当前 degraded 判断，历史计数仍保留；既有节点心跳的累计错误告警语义未在本轮改动。

### 当前落地范围

四足首个接入为 P05W 的只读台架 launch，配置姿态、关节和 UWB 三项观测功能。未迁移其他机型的装配机器人动作 launch，也未以公共、未认证的清单消息替代现有运控/HI 许可检查。正式动作功能接入需按产品验证其依赖规则、可信输入和故障处置；云导入/同步、自动重连和 UWB 计数回退恢复仍未实现。

清单和单机覆盖在启动时读取，首版不热加载；修改安装事实或部署路径后需正常重启对应预览，不会自动改变正在运行的硬件 owner 或权限。
