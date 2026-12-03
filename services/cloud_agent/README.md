# 本地设备身份和远程支持客户端

`openember::cloud_agent_client` 是 Linux 私有 Unix HTTP 客户端。通过 Kconfig `OPENEMBER_SERVICE_CLOUD_AGENT` 或 `services/cloud_agent/CMakeLists.txt` 接入；产品链接该 target 并包含 `openember/cloud_agent/client.hpp`。

```cpp
openember::cloud_agent::Client client; // /run/robotsboard-device/control.sock
const auto status = client.Call("status");
```

本客户端仅对接同机的 RobotsBoard 设备控制服务，不调用平台 HTTP，不保存凭证，不执行 Shell，也不管理电机状态。Agent 的唯一源码位于兄弟工程 `robotsboard-cloud/robot-agent/`。安装与身份流程见[设计记录](../../docs/design/remote-support.md)。

## 私有接口

| operation | 请求字段（JSON） | 行为 |
| --- | --- | --- |
| status | 无，GET | 本地已保存的身份元数据、配置就绪与当前支持会话 |
| activate | actor、activation_code、可选 replace（bool） | 激活或显式替换本地身份 |
| start | actor、confirmed=true、可选 ttl_minutes（默认 120） | 主动开启，时长仅 30/120/1440 分钟 |
| stop | actor | 关闭本机支持会话 |

`actor` 必须从服务端已认证会话确定，不能相信浏览器传入。平台地址、文件路径和 Shell 命令不属于写接口。状态不包含秘密；本地已保存身份不代表此刻云端认证有效。返回 JSON 必须包含 bool 类型的 `ok`；调用者还需检查 `ok`，业务失败可能在有效 HTTP 响应中返回。

socket 必须为绝对路径、真实 socket、禁止 other 权限；Agent 默认 0660，运行目录 0750。Web 运行用户通过专用 `robotsboard-control` 组访问 socket，私钥目录仍仅 Agent 用户可读。修改组后需重启进程以获得新权限。

## 线程和超时

Call 是同步、有界操作，必须放入工作线程，不能在 Mongoose/其他 HTTP 事件回调中执行。status 整体期限 2 秒，写操作 20 秒；请求最多 4 KiB、响应最多 64 KiB。使用非阻塞 socket 和单调时钟期限，析构时关闭连接。

产品应提供用户绑定的异步结果，不记录请求体或激活码；超时后显示结果未知并读回状态，不能自动重放开启/激活。Web 页离开后停止状态轮询，认证失败不自动操作。启动/刷新/认证不得隐式开启远程访问。

OpenEmber Quadruped 的参考接入位于 `apps/web_console/device_bridge.*`：后台队列、短期结果、会话用户隔离、同源写校验、状态缓存，以及产品 `docs/device-activation.md` 的设置页和部署说明。
