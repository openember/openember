# 通用里程计消息接入边界

统一协议位于 `openember-msgs`：`geometry/v1` 提供三维几何、完整 6×6 协方差、
`FrameSampleMetadata` 与单条 `TransformStamped`；`navigation/v1` 提供 `Odometry`。
权威语义见消息库的
[`docs/odometry-contract.md`](https://github.com/openember/openember-msgs/blob/main/docs/odometry-contract.md)，
使用摘要见[文档中心](https://openember.org/docs/msgs/navigation)。

## 当前可用范围

本批只实现统一消息。框架现有 `GetOpenEmberMsgs.cmake` 将 LOCAL 消息仓作为 CMake 子工程，
由消息仓枚举并生成新 proto，无需在框架复制定义或额外手写一套结构。
节点链接 `openember::msgs_cpp` 后可包含：

```cpp
#include "openember/msgs/navigation/v1/odometry.pb.h"
#include "openember/msgs/geometry/v1/geometry.pb.h"
```

本地协议开发使用 `OPENEMBER_MSGS_SOURCE=LOCAL` 与
`OPENEMBER_MSGS_LOCAL_SOURCE=/absolute/path/to/openember-msgs`。
旧 FETCH 归档和 `openember-msgs.revision` 记录的历史基线不会自动变成新协议；
正式更新依赖基线应在消息提交可获取、集成验证后进行。
消息 target 以 `OPENEMBER_GEOMETRY_CONTRACT_VERSION`、`OPENEMBER_ODOMETRY_CONTRACT_VERSION`、
`OPENEMBER_TRANSFORM_CONTRACT_VERSION` 值 1 声明本次能力。

已有 `Pose2D`、`Twist2D` 和传感器类型保持 wire 兼容。`MotionState` 是控制状态，
IMU 是传感器观测，均不改成机器人位姿估计。消息的 valid/status 不等于运动许可。

## 后续实现职责

- 框架：几何校验与变换运算、时钟和参考会话检查、来源选择、历史缓存与查询；按实际消费者需求接入。
- 通用估计组件：轮式里程计、IMU/外部观测融合等，分别声明输入和预测/退化语义。
- 产品工程：轮径/轮距、足端接触和运动学、SDK 适配、标定、估计器配置及具体启动端点。
- ROS 2 桥接：独立可选组件，显式映射时间、有效性和协方差；核心消息不依赖 ROS。

建议先分别发布 `/odometry/<source_id>/state`，由产品配置选定消费来源；
相同估计导出的 `/frames/<source_id>/transform` 复制状态时刻与参考会话。
估计器重置、原点变化或时间倒退后开启新参考会话，消费者不跨会话连接轨迹。
这两条主题目前是接入建议，尚无默认服务或自动发布节点。
