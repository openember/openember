# 离线运行软件包

`ember package` 使用框架工具生成离线包；构建端使用 Python 3 标准库，设备端安装器与运行入口使用 `/bin/sh`，不需要 Python、Bash 或 jq。设备须提供 GNU coreutils（含 sha256sum、readlink、stat、mktemp、mv -T）、find、awk、sed 及 util-linux 的 flock；注册服务时还需 systemd，管理员设置目录所有权使用 chown。首版在 Ubuntu 22.04 验证，不宣称兼容所有 BusyBox 镜像。首版支持同架构原生 ELF 构建，打包机需要 CMake、readelf、ldd、strip；已有 ELF RPATH 过短、无法原地改写时需要 patchelf。设备运行无需开发 CLI、Git、源码、编译工具或 NFS。

设计见[发布与自启动方案](../../docs/design/runtime-release-and-autostart.md)。构建和安装均不自动启动应用、配置 CAN 或使能电机。

## 产品接入

在产品顶层所有运行 targets 定义后加入（ember new 模板已接入）：

```cmake
include("${OPENEMBER_DIR}/cmake/OpenEmberRelease.cmake")
openember_export_release_targets()
```

重新配置后生成 release-targets.json；包只收集声明的已配置 targets，不扫描 bin 猜测功能。声明使用 `products/<model>/release.json`，这是此前暂定 release.yaml 的具体格式，构建时将声明编译成设备端需要的文本清单和启动环境，设备端不解析 JSON。

| 字段 | 语义 |
| --- | --- |
| schema_version | 当前为 1 |
| application / model | 应用标识和机型 |
| install_root / log_root | 默认安装根和日志根 |
| launch | 包内 launch 相对路径 |
| targets | 运行 CMake targets，必须包含 launch_manager |
| system | /etc/os-release 的明确要求，例如 ID、VERSION_ID |
| resources | source、destination 相对路径，可指定外部 root |
| asset_roots | 必须通过 --asset-root NAME=DIR 指定的外部资产根 |
| optional_asset_roots | 可选外部资产根；不提供时跳过引用它的 resources，提供时按正常完整性检查收集 |
| required_files | 实例文件；area 为 config 或 credentials，path 为相对路径 |
| environment | OPENEMBER_* 环境；支持 `{release}`、`{config}`、`{credentials}`、`{log}`、`{user}` |
| device_environment | 上述环境中允许 environment.conf 覆盖的键，版本路径不应列入 |
| service | name、requires、after，前置服务由产品声明 |
| activation | 可选 prepare：包内产品实例准备脚本的相对路径 |

可选资源根与必需根不得重名，未知 --asset-root 仍报错。可选根一旦提供，缺失的声明文件同样报错，不会悄悄跳过。可用于显式随包交付设备身份 Agent；基础安装器不因此增加 Python 运行依赖，扩展的安装和运行依赖由扩展自身声明。

目录资源递归收集实际文件并物化源码软链。单个文本资源可用 replace 字典从同一份开发 launch 派生安装路径，每个替换源必须存在，避免维护第二份节点依赖图。

```bash
ember package --product <model> --build-dir build/<arch>/<model> \
  --release <release-id> --output <output-directory> \
  --asset-root <declared-name>=<local-resource-directory>
```

先构建声明 targets，再打包；package 不隐式编译或覆盖同名归档。默认剥离调试符号，排障包可用 --keep-symbols。`ember install` 仍安装开发 CLI。

归档附 SHA-256 文件；manifest 记录实际交付文件摘要、大小、权限和兼容要求。构建时生成 build-metadata.json，记录 CMake 产品/框架版本、架构、编译器、构建类型、.config 和 config.cmake 摘要及 Kconfig 功能开关；打包只读构建元数据，不调用 Git，也不读取 .git。源码 revision 可由 CI 配置 OPENEMBER_SOURCE_REVISION 供追溯，留空不阻止打包。配置摘要不能唯一标识源码，故独立发布版本和实际交付摘要仍须保留；不分发可能含本机路径的完整 .config。动态依赖闭包从实际 ELF 收集，RPATH 改为版本内相对目录；加载器、libc 等由目标系统提供。额外 dlopen 库（例如 ONNX provider）、可分发资源和许可证须由产品声明。

## 执行位置与进度

建议先把归档和旁附 .sha256 复制到设备本地磁盘（例如 /data/packages），在本地校验、解压后再执行安装或激活。NFS 共享目录可以用于开发交付，但直接在其中执行时，校验和复制仍依赖该网络挂载；网络中断可能使 Linux 的 hard NFS 挂载等待 I/O。发布版本安装到本地存储后才不依赖开发机 NFS。

安装器启动即输出加载提示；校验期间显示枚举、内容校验、文件计数和权限阶段，复制前显示目标路径。交互终端用同一行更新当前文件，重定向日志每十个文件输出一次进度。进度只表示当前工作，不会强制中断慢速文件系统；已处于内核 I/O 等待时，也不能承诺 Shell 超时立即生效。

## 一条命令准备并激活

在新发布包的解压目录执行：

```bash
sudo ./activate.sh
```

它调用同包 install.sh setup，自动安装本包版本、执行产品实例准备、注册服务、以运行用户进行只读预检；预检通过后才切换 current 并 daemon-reload。无需另行输入版本号或逐个执行 install/activate/service。默认不启动程序、不启用开机启动，也不停止正在运行的实例。

```bash
sudo ./activate.sh --start           # 完成后启动服务
sudo ./activate.sh --start --enable  # 同时启用开机启动
```

已经安装并注册服务、只想设置开机启动时，使用 `sudo systemctl enable <service>.service`，这不需要停止当前进程，也不会立即启动服务。组合激活流程包含安装/版本切换，程序运行时会被安装锁拒绝，拒绝后 --enable 也没有执行；不能将调用过 --enable 当作已经启用，应以 `systemctl is-enabled <service>.service` 的结果为准。

--start 由操作者确认现场可启动后使用；它仍遵循产品初始失能待机规则。运行用户按显式 --user、既有 runtime.conf 用户、sudo 调用者依次选择；root 直接登录且无已有用户时须指定 --user。支持 --root、--log-root、--profile、--replace。--profile 原样交给产品准备脚本，框架不内置某个产品的目录或凭据规则。

产品在 activation.prepare 声明随包交付的脚本，接收 --root DIR、--user USER 和可选 --profile DIR；只准备实例文件，不能启动硬件或服务。发布中的 hook 自动设为 0755，并纳入完整性清单。产品应只导入缺失文件，保留既有配置和凭据，不以模板替代标定或伪造密钥。没有 hook 的产品也可使用统一入口，缺失必需文件时预检会报错。

整个准备过程持有安装独占锁，应用正在运行时拒绝执行。失败会停止后续步骤，不启动、不启用服务，也不将失败候选设为 current；已安装的候选、已导入的缺失文件或已写入的服务文件可能保留供检查，不承诺自动事务回滚。默认不覆盖不同内容的已有 unit，明确审核后使用 --replace。

root 执行时通过 util-linux runuser 以配置用户预检；产品 hook 可以声明自己的基础工具需求。--unit-dir 可用于临时目录验证，此时不执行 daemon-reload，且禁止 --start/--enable；这是检查文件流程，不能代替正式服务验收。--help 查看选项。以下低层命令继续用于分步安装及人工回滚。

## 安装、激活与回滚

先校验归档摘要，再解压可信来源的包；摘要不是数字签名。解压目录包含 activate.sh、install.sh 和 payload，须保留在一起。打包器显式设置设备端安装和运行脚本为 0755；归档、解压和安装保留权限，可直接执行 ./install.sh，无需手动 chmod。设备格式 2 中 manifest.json 供追溯；SHA256SUMS、release.files、release.modes 用于内容、精确文件集和权限检查；打包生成的 release-metadata.sh、release-environment.sh 是可信发布代码。发布路径不允许换行、制表符或反斜杠，支持空格。

```bash
./install.sh --root /data/<application> install
./install.sh --root /data/<application> activate <release-id>
./install.sh --root /data/<application> verify
```

生产安装目录通常需要管理员；--root 可指向无特权测试目录。install 不选择 current、不创建服务、不启动程序。activate 只选择已安装且校验通过的版本；停止后选回旧 release-id 即人工回滚。同标识不同内容不可覆盖。

| 操作 | 是否选择版本 | 是否启动服务 |
| --- | --- | --- |
| `install.sh install` | 否，仅安装候选 | 否 |
| `install.sh activate <release-id>` | 是，更新 `current` | 否 |
| `activate.sh` | 是，安装、准备、预检后选择本包 | 默认否；显式 `--start` 才启动 |
| `systemctl start <service>.service` | 否，使用当前选择 | 是；已运行时不替换现有进程 |
| `systemctl enable <service>.service` | 否 | 否，仅设置开机启用 |

已安装不等于已激活。`systemctl start` 不会扫描 `releases/` 或选择版本号最大的目录；新包只执行 install 时，再次 start 仍使用旧 current。版本切换必须先正常停止本安装及独立开发实例，预检候选后执行 activate，再 start。已启用的开机设置沿用新选择，无需每次重新 enable。服务声明或产品准备步骤有变化时，停机后重新执行组合入口 activate.sh。

核对版本应同时检查 `readlink -f /data/<application>/current`、服务状态和运行进程的实际可执行文件路径。应用启动后固定版本目录，刷新 Web 或改动静态资源不更新已有后端进程。具体服务名、运行账号和设备停机要求由产品操作文档提供。

设备配置和凭据放在 root/config、root/credentials；发布模板仅供核对，不自动伪造实例配置。升级保留实例文件和日志，不自动迁移标定。安装器与运行入口共享 flock，运行时拒绝安装、激活和服务配置修改，锁跨 exec 保留。这只管理本安装实例；迁移前仍须正常停止旧开发目录/tmux 程序和其他设备 owner。

实例启动配置使用 `config/runtime.conf`，仅支持以下三个键：

```ini
user=<runtime-user>
log_root=/data/log
run_dir=/run/openember-<application>
```

产品允许的设备差异写入 `config/environment.conf`，例如 `OPENEMBER_REAL_GAMEPAD=/dev/input/by-id/<actual-device>`。两者均为逐行 `key=原始值` 文本，不加引号、不做变量展开，不使用 source/eval；支持空行和以 # 开头的注释。重复键、未知键和未声明的环境覆盖会报错。运行版本路径和库路径不能通过设备覆盖项改写。首次 install 不填 runtime user；service --write 负责设置 user、log_root、run_dir，并保留 environment.conf。尚未正式安装的旧 Python 预览格式不做自动迁移，应使用新包；不能将旧 runtime.json 直接改名为 runtime.conf。

## 服务与只读预检

预览服务不写文件；--write 才安装服务，--enable 才额外开机启用，均不立即启动：

```bash
./install.sh --root /data/<application> service --user <runtime-user>
sudo ./install.sh --root /data/<application> service --user <runtime-user> --write
sudo systemctl daemon-reload
```

写服务会设置 config/runtime.conf 的用户、日志根和临时运行目录，赋予用户指定实例目录、凭据目录和日志目录的访问权，不递归改变已有实例文件权限。版本代码独立保存，运行用户不能为 root；账号和硬件访问权限由产品准备。

--log-root 可覆盖日志根；同名不同内容的 unit 需审核后 --replace。--write --enable 只执行 daemon-reload/enable，限真实 /etc/systemd/system；测试用 --unit-dir 临时目录，不调用 systemd。

补齐 required_files 后，以配置的服务用户预检：

```bash
sudo -u <runtime-user> /data/<application>/current/openember-runtime.sh \
  --root /data/<application> --check
```

它检查系统、用户和文件可读性，并调用 launch_manager --check 检查环境展开、设备清单、依赖图及程序/工作目录；不创建 PID、启动记录、router 或子进程，不访问硬件，不替代设备自检或运动许可。

现场条件确认后再单独使用 systemctl start/status/stop/enable 管理声明的服务。systemd 通过 /bin/sh 执行运行入口；运行入口解析自身真实版本目录，固定本次程序、默认资源和库路径，最后 exec launch_manager，不常驻解释器。模板使用 KillMode=mixed、TimeoutStopSec=infinity、SendSIGKILL=no，正常 SIGTERM 先交给 supervisor，保留产品支撑保持和人工处理路径；停止可能等待操作者。该设置不保证断电或强制关机时完成落地。重启服务不恢复运动授权。

首版不写 PAM/udev、不自动验证前置服务业务行为、不做 OTA、自动配置迁移或自动版本回滚，产品须给出准备步骤及实机验收记录。

## 验证

```bash
python3 openember/tools/release/test_release.py
ctest --test-dir <build-directory> -R '^(runtime_release|launch_startup_failure|launch_dependencies)$' --output-on-failure
```

测试用临时目录、简单 ELF 和伪程序，覆盖 CMake/CLI、依赖和重定位、嵌套 manifest、校验、禁用 target 拒绝、实例文件保留、人工回滚、运行锁、服务模板、一键准备/重复执行/预检失败保留旧版本及屏蔽 Python/Bash/jq 的设备入口验证；不调用 systemctl 或真实硬件。launch_startup_failure 还覆盖只读 --check 不创建 PID/日志、原有重复 owner 保护。
