# RobotsBoard Cloud 设备身份与远程支持

状态：已实现并完成隔离验证；2026-12-04 Cloud 和 latent131 Agent/软件包已部署，真实 SN P05W-202612-000001 激活成功，操作者已通过公网打开远程终端。账号选择与 A/B 升级持久化方案已确认、待实施。

## 当前方案与代码归属

Cloud 按已有 SN/UUID 发出 10 分钟一次性激活码，设备本地生成 Ed25519 私钥并签名绑定，之后通过 60 秒挑战换取 10 分钟、仅支持用途的设备 token。私钥不下发、不上云、不经过浏览器。现有 token 设备兼容保留，无自动迁移。中文契约位于兄弟工程 `robotsboard-cloud/docs/详细设计/设备激活与身份认证.md`。

- `robotsboard-cloud/robot-agent/` 维护身份存储、认证、SSH Agent、私有 Unix 控制服务和可选安装器；与 LatentOS 路径及 CPU ID 解耦。
- 框架 `services/cloud_agent/` 只提供复用的私有 Unix HTTP 客户端，见[接入说明](../../services/cloud_agent/README.md)。不持有平台 token 或设备私钥，不在框架重新实现隧道。
- 产品 Web 在已认证、同源校验后的后台工作线程调用客户端，以异步请求/结果方式呈现；产品负责设置界面、部署路径和持久目录。
- 发布工具支持 `optional_asset_roots`，显式提供 Agent 根目录时才收集它；基础包仍不需要 Python。选装 Agent 需要 Python 3.10+、OpenSSH 和受信任 SSH 配置。

远程连接默认两小时，固定可选 30/120/1440 分钟，仅由用户主动开启。激活、认证、重启和轮询不建立隧道，也不延长授权。关闭或身份撤销不表示机器人急停；此前远程启动的后台命令仍需按各自机制管理。

隔离验证包括 Cloud 57 项、控制服务 6 项、Cloud 浏览器 20 项、产品 Web 25 项相关回归及框架发布工具 6 项；设置页另有浏览器验证。Cloud 新迁移、支持账号/网关公钥/Relay 主机信任已部署；真实激活和打开终端已由操作者验证，实际到期断开和 A/B 系统升级仍需单独验收。

## 已确认的后续方案（2026-12-04，待实施）

远程登录改为产品可配置的既有非 root 运维账号，安装允许覆盖，激活向 Cloud 登记。沿用账号现有 sudo 策略，Agent 仍用独立系统账号持有设备身份。data 保留 SN/设备密钥、SSH 登录公钥和每台设备的 SSH 主机密钥；两套 root 镜像提供幂等初始化、账号/属主校正、SSHD 配置及服务恢复，等待 data 挂载后执行。恢复不自动开启远程支持或电机。

完整中文方案与当前部署差距记录在兄弟工程 `robotsboard-cloud/docs/详细设计/远程支持账号与AB升级持久化.md`。本次只记录方案，尚未修改设备 SSH 账号、sudo 权限或持久文件布局。

## 以下为早期调研记录

以下内容保留历史分析依据。其公钥人工审批、候选 API 和未实现状态已由上方一次性激活码流程及实现取代，不作为当前部署契约。

# Remote support: RobotsBoard Cloud integration assessment

Status: integration proposal and verified protocol assessment, 2026-12-03.
The OpenEmber settings page and framework client are not implemented by this
assessment. It does not enable remote access on a robot.

2026-12-03 后续确认：首次绑定采用“平台按已有 SN 生成一次性激活码，设备本地生成身份密钥并提交签名，平台原子绑定公钥并返回结果”。中文主文档位于 `robotsboard-cloud/docs/详细设计/设备激活与身份认证.md`；激活码是平台预先授予的绑定权限，不再额外要求同一次激活重复走公钥申请审批。下文的人工公钥审批属于此前分析备选，实施时以中文主文档的激活流程为准。现有 token 兼容和远程支持需用户主动开启的边界继续有效。

## Existing implementation and source ownership

The platform is RobotsBoard Cloud, `https://cloud.robotsboard.com`.

The local sibling projects contain two generations of the implementation:

- `RobotsBoard/robotsboard-cloud/robot-agent/support_agent.py`: device-token
  authentication, per-session OpenSSH reverse forwarding, HTTPS heartbeat and
  local monotonic expiry. The Cloud backend owns the current session protocol.
- `RobotsBoard/robot-base/robot-agent/`: a later Agent plus `support_control.py`
  (private Unix HTTP control socket), `support_web.py` (controller), and
  `device_auth.py` (optional key enrollment). The controller exposes status,
  start, stop and configure. This Agent retains token-mode compatibility.
- `LatentOS/latentos_web_console/`: its C++ `SupportAgentClient` calls the private
  socket; packaging stages an explicit robot-base revision. The source revision
  recorded there is `c0dc9d9f183f6bc5d3a9eacc3d53b768a729f485`.

The later installation helper reads `/data/.latentos/device/identity.json` and
invokes LatentOS device-info. Those parts are product-specific and cannot be
copied into a generic OpenEmber installer. Do not reimplement the SSH tunnel in
each product or copy the complete LatentOS settings backend.

## Confirmed protocol

Cloud paths use the `/api/v1/support` prefix. Device token authentication
authorizes session creation, heartbeat and close. Platform operators use their
own account permissions and a short-lived, single-use terminal ticket.

1. An explicit device-side start requests a session using a temporary Ed25519
   public key and duration.
2. The Agent pins the trusted Relay host key and establishes
   `ssh -NT -R 127.0.0.1:ALLOCATED_PORT:127.0.0.1:ROBOT_SSH_PORT`.
3. The gateway verifies the robot SSH host key and the support account before
   reporting connected. The forwarded port is internal to the gateway.
4. A Cloud terminal uses WSS and a one-use ticket; browser credentials do not
   become device credentials.
5. Device-side stop terminates SSH before best-effort Cloud notification. Local
   monotonic expiry and Cloud expiry both bound a session. Network reconnection
   does not extend the authorization. Stopping a tunnel does not terminate every
   background command previously launched through it.

The deployed schema and current source accept exactly **30, 120 and 1440 minutes**.
The intended Web default is **120 minutes**; the upstream Agent CLI currently
defaults to 30, so the gateway must explicitly send 120. Arbitrary durations
would require a separate, consistent change to Cloud, Agent and the Web client.

The current Cloud exposes token-mode session endpoints, without the newer
robot-base enrollment/challenge/token routes. Existing token provisioning can
support immediate testing; the proposed key-based enrollment below addresses
first-time setup. Do not silently assume key enrollment is already available or
migrate an existing device credential.

## Follow-up: device identity and authentication

The Cloud code already separates the asset from its support credential:
`Robot.id` is an existing UUID primary key, `Robot.sn` is a unique asset label,
and `SupportCredential` binds a random token digest and SSH settings to that
UUID. `PUT /support/robots/{sn}/credential` already issues or rotates a token;
DELETE revokes it and closes active support sessions. The frontend already has
a credential configuration section. The missing capability is convenient device
enrollment and device-owned public-key authentication, not basic token support.

The earlier attempt needed a human Cloud login to create a temporary asset and
issue its credential. A robot must not store that human's password or user JWT.
Knowing an SN or a CPU identifier does not authenticate a device.

Recommended extension, pending implementation:

1. A device creates a persistent Ed25519 identity key locally. Its private key
   never enters the release payload, browser, Cloud database or exported
   diagnostic configuration. Reinstalling software preserves the key; factory
   reset/replacement is an explicit new binding operation.
2. The device submits a registration request and proof of key possession. An
   administrator selects the existing Cloud robot asset and verifies the public
   key fingerprint through the authenticated local console before approval.
   Selecting/claiming an SN alone never approves the request. An initial request
   may be unbound; only approval assigns the authoritative `Robot.id`.
3. The approved device signs an expiring, single-use Cloud challenge and receives
   a short-lived, device-scoped access token. The first allowed use is remote
   support; this does not grant human asset-management API permissions.
4. An explicit local enable still opens a bounded support session, defaulting to
   two hours. Device registration, authentication and remote-support consent are
   distinct states. Binding/reboot/token renewal never opens a tunnel.

Candidate additive tables are a device-key/registration record (public key,
fingerprint, robot UUID after approval, pending/active/rejected/revoked status,
approver and timestamps) and a short-lived authentication challenge (key,
expected payload/audience, expiry and atomic consumption). Keep the existing
asset UUID and SN rules; do not add another competing device UUID or require a
CPU ID. Hardware IDs can be diagnostic metadata but are not proof of possession.

Candidate APIs cover submit/status, authorized list/approve/reject/revoke, and
challenge/token. Their exact namespace is an implementation decision; keep the
generic device-auth boundary distinct from the existing support session API.
Approval/revocation initially reuse `support.credentials`; connecting continues
to require `support.use` and local consent. Retain current token-mode devices
without an implicit migration. Revocation/replacement must invalidate derived
access tokens and terminate sessions authenticated by the revoked key.

The later robot-base `backend/app/support/device_auth.py` provides an existing
challenge/signature/approval implementation and tests for replay, concurrent
consumption, key replacement and revocation. Extract its small reusable subset;
its mandatory `DeviceIdentity`/CPU-ID binding and wider software/SDK workflows
do not fit the current Cloud schema. Anonymous registration requests need bounded
size/storage, expiry and rate limits. Approval never trusts a device-supplied
role, binding target or SSH settings without explicit review.

Required validation includes unapproved-key rejection, incorrect signatures,
expired/replayed/concurrently consumed challenges, cross-device token rejection,
permission failures, old token compatibility, revoked/replaced key termination,
and proof that registering/authenticating cannot itself start remote support.

## Proposed OpenEmber boundary

```mermaid
flowchart LR
  W[Authenticated product Web] --> C[Reusable framework support client]
  C -->|Private local Unix socket| A[RobotsBoard support Agent]
  A -->|HTTPS session and heartbeat| P[RobotsBoard Cloud]
  A -->|OpenSSH reverse forwarding| G[Cloud Relay]
  G -->|Existing tunnel| S[Robot support SSH account]
```

The Agent remains a separately owned platform component. OpenEmber supplies a
reusable asynchronous client/cache and optional deployment integration. Products
provide platform configuration and the settings UI. A private local socket is
appropriate for this machine-local agent; a new public Link message contract is
not needed just to wrap its existing API.

The Web server must keep its ordinary OS user. LatentOS's root Web process can
access the existing 0600 Agent socket; OpenEmber cannot. A candidate deployment
uses a dedicated control group, a traversable private runtime directory and a
group-accessible socket. Membership grants status/start/stop access, not access
to the device-token file, Agent state or temporary tunnel keys. Do not grant
the Web process root or add arbitrary browser-supplied paths/commands.

The Agent user, robot SSH support user and Web login user are separate
identities. Credentials, trusted public keys and provisioning live in persistent
device configuration, outside a replaceable release directory. Installation
does not open a session; controller startup and remote-session startup are
different operations. Opening a Web page, rebooting, updating, and retrying a
status query must not grant a new session or extend an existing one.

The existing Agent uses Python standard library plus OpenSSH, not third-party
Python packages. Reuse would make Python an explicit optional runtime dependency
of remote support; the existing shell-based base installer must continue to work
without Python when this optional feature is not selected. Agent resource
staging must use a declared source revision/content digest and remain offline at
device installation time.

## Settings interaction

- Centered, single-column cards, maximum width 760px, responsive on narrow screens.
- Omit hardware working mode and policy authorization.
- Remote support initially shows status, one enable/disable button and a
  collapsed connection-settings section. Default duration is two hours, with
  supported 30-minute and 24-hour alternatives.
- Preconfigure the Cloud address during deployment. Normal use does not require
  editing it. An active session's duration and platform are fixed; changes apply
  to a subsequent explicit start.
- Show connecting, connected, closing, expired and unavailable accurately.
  Connected state includes expiry/remaining time. Failed or missing status is
  unknown, not proof that access is off. An unknown start outcome must not be
  automatically replayed, and the user must still have a way to request close.
- Login is required, including server-side action checks and same-origin POST
  handling. There is no role-scope change in this assessment; the previously
  agreed maintainer-only restriction remains specific to the mainboard page.
- Cloud and socket I/O run outside the HTTP event loop. Poll only while the
  settings page is visible; session expiry continues in the Agent without it.

## Verification performed

All tests below used exported source copies in a temporary directory and a
disposable PostgreSQL container, not the Cloud production database:

- Current Cloud remote-support suite: **38 passed**, including actual system
  OpenSSH forwarding, WebSocket terminal roundtrip, device/platform close,
  expiry, heartbeat loss, credential revocation and authorization loss.
- Later robot-base controller/configuration tests: **15 passed**.
- The later Agent was substituted into the disposable current Cloud checkout:
  **4 passed** Agent compatibility tests, including actual OpenSSH and both local
  and platform closure. This verifies token-mode compatibility, not availability
  of key enrollment on Cloud.

Read-only live checks confirmed HTTPS and the OpenAPI schema at the supplied
Cloud domain, and healthy backend/gateway containers. Relay settings currently
advertise `134.175.44.45:2222`. These are deployment observations, not framework
defaults. Trusted Relay/operator public keys were obtained via the existing
authenticated Cloud administration SSH channel, never by disabling host checks.

On latent131 an existing `robotbase-support-control.service` was active, its
private socket belonged to `robot-support-agent`, and status returned closed,
unconfigured, configuration_error. The inspection did not start a session or
modify the service, its accounts, permissions or credentials.

A disposable public terminal probe was prepared, using a local fake robot SSHD,
temporary Cloud device, the real Agent, HTTPS API and WSS terminal. Execution
stopped at administrator login because the deployment's initial credentials no
longer authenticate. No temporary Cloud robot was created and no tunnel was
opened. Public end-to-end verification remains pending a valid test device
credential or an authorized Cloud login. Do not report the live tunnel as tested.
