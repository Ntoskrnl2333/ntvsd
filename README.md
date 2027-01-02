# ntvsd

Windows Native Mode 的 Native 阶段引导器与常驻服务管理器。它由 `smss.exe` 的阻塞式 `BootExecute` 启动，但引导器只负责 **fork 出常驻的自己然后立即退出**，因此 Win32 子系统不受 Native 服务生命周期影响。常驻子进程继续管理 Native 程序，并在 Win32 阶段保持运行。

- 版本：根目录 `VERSION` 为正式版版本号，`VERSION.pre` 为预发布版版本号；构建脚本按渠道生成编译期头文件，CI 和打包脚本按渠道读取对应文件
- 安装目录：`C:\Windows\ntvsd\`
- 产物：`ntvsd.exe` 是 `Subsystem=Native`、入口 `NtProcessStartup`、只导入 `ntdll.dll` 的 x64/x86 可执行文件；`ntvsdctl.exe` 是同架构的 Win32 管理客户端
- 不依赖 NativeShell，也没有 `Session=` 或内置交互 shell
- GitHub Actions：自动测试/构建，`main` 发布正式 Release，`develop` 发布 Pre-release，见 [docs/CI.md](docs/CI.md)

## 工作模型

`BootExecute` 条目是阻塞执行的。安装器将启动项改为：

```text
autocheck autochk *
C:\Windows\ntvsd\ntvsd.exe init
```

`ntvsd.exe init` 是一个短命的引导器：

1. 创建日志目录；
2. 用 `RtlCreateUserProcess` 启动自身的 `--resident` 副本；
3. 记录子进程 PID，关闭进程句柄并立即返回。

父进程不会等待子进程就绪，也不会等待 `default.target` 启动完成。`init` 返回后 `smss.exe` 即可继续启动 Win32；常驻子进程与 Win32 并行运行。

常驻子进程 `ntvsd.exe --resident`：

1. 获取 `C:\Windows\ntvsd\run\ntvsd.lock` 单实例锁；
2. 加载 `C:\Windows\ntvsd\units\`；
3. 若安装有 `default.target`，启动它及其 `Requires=` / `Wants=` 闭包；否则保持空闲；
4. 监督服务、按 `Restart=` 策略重启，并通过命名管道提供 CLI；
5. 持续驻留到显式 `exit`、被终止或系统关闭。它不会因为 Win32 启动、Native 服务全部结束或 `default.target` 停止而自动退出。

```text
smss.exe
  └─ BootExecute: ntvsd.exe init（父）
       └─ fork: ntvsd.exe --resident（子，常驻）
            ├─ default.target / Native services
            ├─ 命名管道 CLI
            └─ C:\Windows\ntvsd\logs\ntvsd.log
  └─ init 返回后：Win32 子系统继续启动
```

这是一个 Native 服务引导器与常驻 supervisor，不是 Windows 的 PID 1 init。它不管理 Win32 进程或 Win32 服务。

ntvsd 的启动流程不再依赖 NativeShell，安装器也不再配置或生成 NativeShell 会话。init 只用 `--resident` 启动自身，不启动交互会话。安装器不会自动删除 `C:\Windows\System32\native.exe`；要彻底卸载 NativeShell，需确认不再使用后另行删除该文件。`ntvsd.exe` 的 CLI 仍需由 Native 进程运行（Win32 PowerShell 不能执行 Native 映像）；Win32 下使用随包提供的 `ntvsdctl.exe`（需要管理员权限）。

如果子进程因锁冲突、unit 加载失败或自身启动错误而退出，`init` 已经返回，Win32 仍会继续启动；原因记录在日志中。

## 功能概览

| 能力 | 说明 |
| --- | --- |
| 单元类型 | 只接受 `.service`、`.target`；其他后缀不会被加载 |
| 依赖 | `Requires=`、`Wants=` 传递闭包；缺失的必需依赖在启动前报错 |
| 排序 | `Before=`、`After=`；依赖默认先于依赖者启动，循环会被拒绝 |
| 冲突 | `Conflicts=`；事务内冲突报错，活动冲突单元会先被停止 |
| 服务 | `Type=simple`、`Type=oneshot`、`RemainAfterExit=` |
| 停止 | `ExecStop=`、`TimeoutStopSec=`；超时后终止停止命令，并终止主进程 |
| 监督 | simple 服务退出检测、`Restart=no/on-failure/always`、`RestartSec=` |
| 目标 | target 聚合依赖；停止 target 时停止其专属服务，保留仍被其他活动单元需要的共享服务 |
| 启动目标 | `--resident` 启动时若存在 `default.target`，自动启动一次其闭包 |
| 启用 | `enable` / `disable` 使用 `WantedBy=` / `RequiredBy=` 生成标记文件 |
| 日志 | 追加写入 `C:\Windows\ntvsd\logs\ntvsd.log`：引导器、supervisor、unit 启停/退出/重启与 CLI 请求 |
| 原生性校验 | 启动前检查 PE `Subsystem=1`、架构匹配、非 DLL，只允许 Native 可执行文件 |
| 界面 | `ntvsd.exe` 同时是 boot 引导器（`init`）、常驻 supervisor（`--resident`）和 Native CLI；`ntvsdctl.exe` 是 Win32 管理客户端。两者都只连接已有 supervisor |
| 启动集成 | `ntvsd.exe init` fork 常驻自身后立即返回，不阻塞 Win32 子系统启动 |

没有实现 timer、统一日志服务、socket activation、cgroup、用户切换、环境变量注入、服务 stdout/stderr 捕获等特性。详见[设计文档](docs/DESIGN.md)与[已知限制](#已知限制)。

## 构建

要求：

- Windows + Visual Studio 2022 或更新版本（含 MSVC C++ 工具）
- WDK 7.1.0 头文件与库，位于 `%WDK_ROOT%`、`C:\WinDDK\7600.16385.1` 或 `tools\wdk\7600.16385.1`

```powershell
# 默认构建 x86 + x64
pwsh scripts\build.ps1

# 只构建一个架构
pwsh scripts\build.ps1 -Architecture x64
pwsh scripts\build.ps1 -Architecture x86

# 预发布渠道（读取 VERSION.pre）
pwsh scripts\build.ps1 -Channel pre
```

产物位于 `build\x64\ntvsd.exe`、`build\x86\ntvsd.exe`，以及 Win32 客户端 `build\x64\ntvsdctl.exe`、`build\x86\ntvsdctl.exe`。构建脚本会验证 `ntvsd.exe` 的 PE `Subsystem=Native` 且导入表只有 `ntdll.dll`，并验证 `ntvsdctl.exe` 是 Windows 控制台子系统。x64 产物在虚拟机中运行验证；x86 产物通过了编译、链接与 PE 检查，但没有在 x86 环境运行过。

版本号来自根目录的两个文件：`VERSION` 保存正式版，只接受纯 `MAJOR.MINOR.PATCH`；`VERSION.pre` 保存预发布版，必须是带预发布后缀的 SemVer（例如 `0.3.1-pre`）。`scripts\build.ps1` 默认读取 `VERSION`，传入 `-Channel pre` 时读取并校验 `VERSION.pre`，然后在 `build\generated\ntvsd_version.h` 生成 `NTVSD_VERSION` 宏供 C 代码使用；`-Version` 可以显式指定本次版本。CI 和打包脚本使用相同的渠道规则，包内的 `VERSION` 文件写入本次实际包版本。

宿主侧单元解析器测试：

```powershell
pwsh scripts\test-host.ps1
```

当前基线为 118 项检查全部通过。测试服务 `tests\svc_stub.c` 是只用于 VM 集成的 Native 小程序，不随发行包安装。

## GitHub Actions CI 与发布

工作流位于 [`.github/workflows/ci.yml`](.github/workflows/ci.yml)：

- `push` 到 `main`：读取 `VERSION`（正式版），测试、构建、打包，并发布正式 Release，标签为 `v<VERSION>`（版本号不变且标签已指向旧 commit 时使用 `v<VERSION>+build.<run_number>`）。
- `push` 到 `develop`：读取 `VERSION.pre`（预发布版，例如 `0.3.1-pre`），同样测试/构建/打包，并发布 Pre-release，标签为 `v<VERSION.pre>.<run_number>`（例如 `v0.3.1-pre.123`）。
- 面向 `main` 的 PR 使用 `VERSION`，面向 `develop` 的 PR 使用 `VERSION.pre`；`workflow_dispatch` 在 `main` 上使用正式版，其他分支使用预发布版。这些运行只构建测试，不发布。
- 构建机为 `windows-2022`；流水线通过 `scripts\ci\setup-wdk.ps1` 自动下载并解包 WDK 7.1.0，并缓存到 `C:\WinDDK\7600.16385.1`。首次运行因下载约 620 MB ISO 会较慢。
- 发布资产：`ntvsd-<version>-x64.zip`、`ntvsd-<version>-x86.zip`、`SHA256SUMS.txt`，其中 `<version>` 是所选渠道的正式版或预发布版版本号。
- 发布新正式版本前修改 `VERSION`；更新下一轮预发布版本前修改 `VERSION.pre`。当前仓库为 `VERSION=1.0.0`、`VERSION.pre=0.3.1-pre`。
- 仓库使用 Git SHA-256 对象格式；检出和 artifact action 使用 v7。`release` job 需要 `GITHUB_TOKEN` 具有 `contents: write`，工作流顶层默认只读，只有该 job 请求写权限。

完整规则、标签策略和仓库权限设置见 [docs/CI.md](docs/CI.md)。

## 安装

先打包：

```powershell
pwsh scripts\package.ps1
# 输出 dist\ntvsd-<version>-x64.zip、dist\ntvsd-<version>-x86.zip 与 dist\SHA256SUMS.txt
```

在目标 Windows 的解压目录中，以管理员身份运行 PowerShell：

```powershell
.\install.ps1 -RegisterBoot
```

安装脚本会：

1. 把 `ntvsd.exe`、`ntvsdctl.exe`、`README.md`、`LICENSE`、`VERSION`、文档和示例复制到 `C:\Windows\ntvsd\`，保留已有的 `units\`，并创建 `logs\`；包内的 `VERSION` 是本次打包的正式版或预发布版版本号；
2. 不创建 `default.target`，也不创建任何会话服务；
3. 使用 `-RegisterBoot` 时，把原 `BootExecute` 保存到 `boot-execute.original.txt`，然后替换为 `autocheck autochk *` 加 `C:\Windows\ntvsd\ntvsd.exe init`。**其他非 autocheck 条目会被移除**（例如 NativeShell 的 `native Hello World!`）。脚本会打印被移除的条目；
4. 对旧的 `Session=` 配置或 `native-shell.service` 给出警告，但不会自动改写 unit 文件；
5. 不删除 `C:\Windows\System32\native.exe`。要彻底卸载 NativeShell，请在确认不再需要它后另行删除该文件。ntvsd 本身不再引用它。

`BootExecute` 是阻塞式的，但 `init` 引导器只等待自身 fork 成功就返回，不等待 Native 服务或 `default.target`。这保证 Win32 启动不受 Native 单元影响，也意味着服务启动可能晚于 Win32。

升级或卸载前需要停止常驻子进程；安装器检测到 `ntvsd` 正在运行时会拒绝继续。在 Win32 阶段可以：

- 在管理员 Win32 PowerShell 中执行 `C:\Windows\ntvsd\ntvsdctl.exe exit`；或在 Native 客户端执行 `C:\Windows\ntvsd\ntvsd.exe exit`；或
- 在管理员 Win32 PowerShell 中执行 `Stop-Process -Name ntvsd -Force`。这会直接结束 supervisor，已启动的服务进程可能残留，需要自行处理。

卸载：

```powershell
.\uninstall.ps1            # 移除 BootExecute 条目，保留文件
.\uninstall.ps1 -RestoreBoot  # 同时恢复 boot-execute.original.txt 中的原始条目
.\uninstall.ps1 -Purge     # 移除条目并删除 C:\Windows\ntvsd
```

如果 `boot-execute.original.txt` 中保存的原始列表含 NativeShell 条目，`-RestoreBoot` 会把它恢复；在已经删除 `native.exe` 的机器上不要使用该选项来恢复 NativeShell。

安装后的目录：

```text
C:\Windows\ntvsd\
├─ ntvsd.exe
├─ ntvsdctl.exe            ← Win32 管理客户端（管理员）
├─ units\                 ← 放 .service / .target
├─ run\                   ← supervisor 锁文件
├─ logs\                  ← ntvsd.log（追加写入）
├─ docs\
├─ examples\
├─ README.md
├─ VERSION                 ← 本次打包的版本号（正式版或预发布版）
└─ boot-execute.original.txt   ← 注册 BootExecute 时生成
```

## 使用

原生的 `ntvsd.exe` 是 Native 映像，Win32 进程不能直接运行它；Win32 下使用随包提供的 `ntvsdctl.exe`（普通 Win32 控制台程序，必须从管理员提示符运行）。常驻 supervisor 由 boot 引导器启动；Native 客户端仍可调用 `ntvsd.exe` 的 CLI。两者接受相同命令、都不按需启动 supervisor：

```text
C:\Windows\ntvsd\ntvsdctl.exe status
C:\Windows\ntvsd\ntvsdctl.exe list-unit-files
C:\Windows\ntvsd\ntvsdctl.exe enable hello.service
C:\Windows\ntvsd\ntvsdctl.exe start hello.target
C:\Windows\ntvsd\ntvsdctl.exe status hello.service
C:\Windows\ntvsd\ntvsdctl.exe is-active hello.service
C:\Windows\ntvsd\ntvsdctl.exe stop hello.target
C:\Windows\ntvsd\ntvsdctl.exe exit
```

`exit` 停止所有 unit（包括 target）并退出常驻 supervisor；它不影响已经在运行的 Win32。直接强制结束 `ntvsd` 不会运行 `ExecStop=`，也不会清理由它启动的服务进程。`ntvsdctl.exe` 的程序名是 `ntvsdctl`，`help` 与 `version` 在本地处理，其余命令通过命名管道发送给常驻 supervisor。

CLI 的完整命令表、退出码与管道协议见 [docs/CLI.md](docs/CLI.md)。命名管道只授予 SYSTEM 与内置 Administrators 组访问权限；Win32 端必须以管理员身份运行 `ntvsdctl.exe`，其他用户连接会被拒绝。

### 启动时启用的服务

`enable` 使用标记文件将服务挂到 target 的 `Wants=` / `Requires=` 闭包。示例：

```ini
# C:\Windows\ntvsd\units\default.target
[Unit]
Description=Native boot target
Wants=hello.service
After=hello.service
```

```ini
# C:\Windows\ntvsd\units\hello.service
[Unit]
Description=Hello native service

[Service]
Type=simple
ExecStart=C:\Windows\ntvsd\bin\hello-native.exe
Restart=on-failure
RestartSec=1s

[Install]
WantedBy=default.target
```

```text
C:\Windows\ntvsd\ntvsd.exe enable hello.service
```

常驻 supervisor 启动时会自动启动 `default.target`。示例中的 `hello-native.exe` 是占位路径，发行包不包含该程序；请替换为自己构建的 Native 可执行文件。`C:\Windows\ntvsd\examples\units\` 中的示例不会被安装脚本复制到活动 `units\` 目录。

所有键、默认值、依赖与停止语义见 [docs/UNITS.md](docs/UNITS.md)。

## 日志

引导器和常驻 supervisor 将事件追加到：

```text
C:\Windows\ntvsd\logs\ntvsd.log
```

每次日志调用以本地时间戳（`YYYY-MM-DD HH:MM:SS.mmm`，由系统时区转换）开头；消息可以包含换行，因此命令响应的后续行没有独立时间戳。当前记录的内容包括：

- `init` 引导器启动常驻子进程的成功/失败与 PID；
- supervisor 获取锁、加载 unit 数量、启动 `default.target` 的结果、进入命令循环、退出；
- service 进程启动（PID）、启动失败、oneshot 状态、进程退出码、停止、`ExecStop` 警告、重启调度；
- 通过命令管道收到的请求、返回码与响应正文（长响应会被日志行缓冲截断）；
- 错误路径的诊断信息。

日志只记录 ntvsd 自身事件，不捕获服务的 stdout/stderr；Native 服务应自行写文件或使用系统显示。日志目前 **不自动轮转**，长期运行需要自行归档/清理。日志写入失败不会影响启动或服务监督。

## 架构与行为要点

- **三段进程角色**：`ntvsd.exe init` 是短命 boot 引导器；`ntvsd.exe --resident` 是常驻 supervisor；其余参数是 CLI。不再有 `--daemon` 名称，也没有 NativeShell 或会话服务。
- **fork 自身**：引导器用 `RtlCreateUserProcess` 启动 `C:\Windows\ntvsd\ntvsd.exe --resident`，父进程只检查创建成功、记录 PID、关闭句柄并返回；不等待子进程进入命令循环，不等待 `default.target`。
- **Win32 并行**：引导器退出后 `smss.exe` 立即继续。常驻子进程与 Win32 并行运行，并在 Win32 阶段继续监督 Native 服务。没有 Native 阶段结束标志或自动交接。
- **启动目标**：子进程加载 unit 后若存在 `default.target` 就启动一次其闭包；之后一直驻留，target 停止或失败不会让它退出。
- **单实例与锁**：常驻子进程独占打开 `run\ntvsd.lock`；重复实例会记录错误并退出。
- **unit 加载**：每次处理命令前重新扫描 `units\`，合并 target 的启用标记，并保留仍在运行的 runtime-only 单元。
- **原生校验**：创建进程前检查 PE `Subsystem=1`、架构匹配、非 DLL；`RtlCreateUserProcess` 返回后再次检查。
- **自动重启**：supervisor 轮询检测服务退出，按 `Restart=` 策略和 `RestartSec=` 重启。
- **日志**：`logs\ntvsd.log` 追加写入，用于调试；见[日志](#日志)。
- **状态仅驻留内存**：没有跨 supervisor 重启的状态持久化；被强杀或崩溃后不会接管遗留进程。

更完整的语义、启动流程、日志实现与安全边界见 [docs/DESIGN.md](docs/DESIGN.md)。

## 已知限制

- 它只管理 Native 服务和 Native 目标，不管理 Win32 子系统或 Win32 服务；它也不是 Windows 的 PID 1 init。
- 引导器不等待常驻子进程就绪或 `default.target` 启动；`init` 返回时目标可能尚未启动完成。若子进程启动失败，Win32 仍会继续，问题只能从日志/启动画面得知。
- 不提供 NativeShell 或任何交互 shell；Native CLI 需要由 Native 进程调用，Win32 下使用 `ntvsdctl.exe`。
- 命名管道由常驻 supervisor 在 SYSTEM 上下文创建，DACL 只授予 SYSTEM 和 Administrators；非管理员或受限令牌的 Win32 客户端连接会被拒绝。没有可配置 ACL 或远程 IPC。
- 常驻 supervisor 在 Win32 阶段继续运行，升级/卸载前必须显式停止（`exit` 或强制结束）。强制结束不会运行 `ExecStop=`，已启动的服务进程可能残留；`uninstall.ps1 -Purge` 目前只检查 supervisor 是否运行，不检查这些遗留服务。
- 服务只跟踪直接创建的主进程；服务的子进程不会被自动枚举、终止或收养。
- 日志仅追加、不自动轮转，不捕获服务 stdout/stderr，也不提供日志级别配置。
- 不接入 Windows 关机/重启通知；系统关闭时不会保证调用 `ExecStop=`。
- 只支持 `.service`、`.target`；单元名、unit 文件文本、命令路径按 ASCII 处理；非 ASCII 路径/名称不在支持范围内。
- 每个服务只支持一个 `ExecStart`、一个 `ExecStop`；不支持环境变量、参数转义模板、`ExecStartPre/Post`、用户/组切换。
- 依赖排序是串行拓扑排序；`Requires=` / `Wants=` 默认带有“依赖先于依赖者”的排序边，并允许 `Before=` / `After=` 补充边。
- 不支持 start rate limit；配置了 `Restart=always` / `on-failure` 且程序快速失败时会按 `RestartSec=` 持续重启。
- 停止进程使用 `NtTerminateProcess`；不会自动枚举或终止服务自己创建的子进程。
- `init` 和常驻 supervisor 使用固定的安装路径 `C:\Windows\ntvsd\`。
- x86 仅验证了构建产物格式，未在 x86 Native 环境运行；x64 已在 Windows 10 22H2 虚拟机测试。
- 没有统一的集成测试自动驱动脚本；VM 测试需要管理员安装、修改/恢复 `BootExecute` 并通过 VNC 交互。测试记录见 [docs/TESTING.md](docs/TESTING.md)。

## 文档与测试证据

- [docs/DESIGN.md](docs/DESIGN.md)：架构、自 fork 生命周期、日志、事务语义、启动集成、安全与限制
- [docs/UNITS.md](docs/UNITS.md)：service/target 文件格式、全部键与 `default.target` 启动语义
- [docs/CLI.md](docs/CLI.md)：Native CLI 与 Win32 `ntvsdctl.exe`、退出码、IPC、日志与权限边界
- [docs/TESTING.md](docs/TESTING.md)：宿主机与 Windows 10 VM 验证记录、日志和进程证据
- [docs/CI.md](docs/CI.md)：GitHub Actions 构建、WDK 缓存、标签与 Release 发布规则
- [docs/test-evidence/](docs/test-evidence/)：回归的输出、日志和进程事件轨迹
- [tests/units/](tests/units/)：用于 VM 回归的 `.service` / `.target` 夹具

## 许可证

MIT，见 [LICENSE](LICENSE)。本项目以 `native-starter` 的构建骨架为起点，源码为 ntvsd 自行实现。
