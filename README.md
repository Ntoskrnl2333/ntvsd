# ntvsd

Windows Native Mode 的 **Native 阶段 init** 与轻量服务管理器。它由 `smss.exe` 的阻塞式 `BootExecute` 启动，在 Win32 子系统之前运行，只管理 Native 程序：提供 **service** 与 **target** 两种 unit，并额外提供一个 `Session=` 交互会话。它不管理 Win32，也不是 Windows 的 PID 1 init。

- 版本：由根目录的 `VERSION` 文件提供；构建脚本生成编译期头文件，CI 和打包脚本直接读取该文件
- 安装目录：`C:\Windows\ntvsd\`
- 产物：`Subsystem=Native`、入口 `NtProcessStartup`、只导入 `ntdll.dll` 的 x64/x86 可执行文件
- 已在 Windows 10 Pro x64 虚拟机的 `BootExecute` / NativeShell v0.14.1 阶段实测
- GitHub Actions：自动测试/构建，`main` 发布正式 Release，`develop` 发布 Pre-release，见 [docs/CI.md](docs/CI.md)

## 工作模型

`BootExecute` 条目是阻塞执行的。安装器将启动项改为：

```text
autocheck autochk *
C:\Windows\ntvsd\ntvsd.exe init
```

`ntvsd.exe init` 本身就是 supervisor，不再启动后台 daemon，也不会在启动后提前返回：

1. 加载 `C:\Windows\ntvsd\units\`，解析 `default.target` 的 `Session=` 配置；
2. 启动 `default.target` 及其 `Requires=` / `Wants=` 闭包，并等待其中的 oneshot 完成；
3. 启动 `Session=` 指定的交互会话服务（通常是一个 Native shell）；
4. 在前台监督所有 unit，同时通过命名管道服务 CLI 请求；
5. 会话服务退出且不再有计划中的重启，或者收到 `ntvsd.exe exit` 时，停止全部 unit 并退出；
6. `ntvsd.exe init` 返回后，`smss.exe` 才继续启动 Win32 子系统。

因此，**Native 阶段结束之前 `smss.exe` 不会启动 Win32**；NativeShell 关闭后 Windows 继续正常启动。init 不负责启动、停止或监督任何 Win32 服务，也不会在 Win32 启动后继续驻留。

会话由 `default.target` 的 `Session=` 指定，例如：

```ini
# C:\Windows\ntvsd\units\default.target
[Unit]
Description=Native boot target
Session=native-shell.service
```

```ini
# C:\Windows\ntvsd\units\native-shell.service
[Unit]
Description=Native interactive session

[Service]
Type=simple
Restart=no
ExecStart=C:\Windows\System32\native.exe
```

`native-shell.service` 由 init 在 `default.target` 闭包启动完成后单独启动；不要把它写进 `default.target` 的 `Wants=` / `Requires=`，也不要对它执行 `enable`（init 会把这种配置视为错误）。若会话配置为 `Restart=always`，交互 shell 退出后会被重启，Native 阶段会一直持续，直到显式停止它或执行 `ntvsd.exe exit`。

`default.target` 不存在、缺少 `Session=`，或会话服务不是 `Type=simple` 时，init 会在启动画面报告错误并直接返回，让 `smss.exe` 继续启动 Win32；它不会挂住启动。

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
| 启用 | `enable` / `disable` 使用 `WantedBy=` / `RequiredBy=` 生成标记文件 |
| 会话 | `default.target` 的 `Session=` 指定交互会话服务；其生命周期决定 Native 阶段何时结束 |
| 原生性校验 | 启动前检查 PE `Subsystem=1`、架构匹配、非 DLL，只允许 Native 可执行文件 |
| 界面 | 单个 `ntvsd.exe` 同时是阻塞式 `init` 和 CLI；CLI 只连接已经运行的 init，不会按需拉起 |
| 启动集成 | 以 `C:\Windows\ntvsd\ntvsd.exe init` 接管 `BootExecute` 的 Native 阶段 |

没有实现 timer、统一日志、socket activation、cgroup、用户切换、环境变量注入、服务 stdout/stderr 捕获等特性。详见[设计文档](docs/DESIGN.md)与[已知限制](#已知限制)。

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
```

产物位于 `build\x64\ntvsd.exe`、`build\x86\ntvsd.exe`。构建脚本会验证 PE `Subsystem=Native` 且导入表只有 `ntdll.dll`。x64 产物在虚拟机中运行验证；x86 产物通过了相同的编译、链接与 PE/导入检查，但没有在 x86 Native 环境运行过。

版本号的唯一来源是根目录的 `VERSION` 文件。`scripts\build.ps1` 读取并校验 SemVer 后，在 `build\generated\ntvsd_version.h` 生成 `NTVSD_VERSION` 宏供 C 代码使用；CI 和打包脚本直接读取同一个 `VERSION` 文件。

宿主侧单元解析器测试：

```powershell
pwsh scripts\test-host.ps1
```

当前基线为 139 项检查全部通过。测试服务 `tests\svc_stub.c` 是只用于 VM 集成的 Native 小程序，不随发行包安装。

## GitHub Actions CI 与发布

工作流位于 [`.github/workflows/ci.yml`](.github/workflows/ci.yml)：

- `push` 到 `main`：测试、构建、打包，并发布正式 Release，标签为 `v<version>`（版本号不变且标签已指向旧 commit 时使用 `v<version>+build.<run_number>`）。
- `push` 到 `develop`：同样测试/构建/打包，并发布 Pre-release，标签为 `v<version>-pre.<run_number>`。
- 面向 `main`/`develop` 的 PR 和 `workflow_dispatch` 只构建测试，不发布。
- 构建机为 `windows-2022`；流水线通过 `scripts\ci\setup-wdk.ps1` 自动下载并解包 WDK 7.1.0，并缓存到 `C:\WinDDK\7600.16385.1`。首次运行因下载约 620 MB ISO 会较慢。
- 发布资产：`ntvsd-<version>-x64.zip`、`ntvsd-<version>-x86.zip`、`SHA256SUMS.txt`。
- `<version>` 来自根目录的 `VERSION` 文件；新正式版本请先修改该文件。
- 仓库使用 Git SHA-256 对象格式；检出和 artifact action 使用 v7。`release` job 需要 `GITHUB_TOKEN` 具有 `contents: write`，工作流顶层默认只读，只有该 job 请求写权限。

完整规则、标签策略和仓库权限设置见 [docs/CI.md](docs/CI.md)。

## 安装

先打包：

```powershell
pwsh scripts\package.ps1
# 输出 dist\ntvsd-<version>-x64.zip、dist\ntvsd-<version>-x86.zip 与 dist\SHA256SUMS.txt
```

在目标 Windows 的解压目录中，以管理员身份运行 PowerShell。若要让安装器生成 `default.target` 和 NativeShell 会话服务：

```powershell
.\install.ps1 -RegisterBoot -SessionExec 'C:\Windows\System32\native.exe'
```

如果 `units\default.target` 和其中的 `Session=` 服务已经存在，可省略 `-SessionExec`：

```powershell
.\install.ps1 -RegisterBoot
```

安装脚本会：

1. 把 `ntvsd.exe`、`README.md`、`LICENSE`、`VERSION`、文档和示例复制到 `C:\Windows\ntvsd\`，保留已有的 `units\`；
2. `-SessionExec` 非空时，写入 `units\native-shell.service`（不存在时）并创建带 `Session=native-shell.service` 的 `default.target`（不存在时）；已有文件内容冲突会报错；
3. 使用 `-RegisterBoot` 时，把原 `BootExecute` 保存到 `boot-execute.original.txt`，然后将其替换为 `autocheck autochk *` 加 `C:\Windows\ntvsd\ntvsd.exe init`。**其他非 autocheck 条目会被移除**（例如原来的 `native Hello World!`），因为它们应由 Native init 作为 unit 或会话启动。脚本会打印被移除的条目。

`BootExecute` 是阻塞式的，所以其他条目不能放在 `ntvsd.exe init` 之后再期望它们先于 Win32 执行。修改 `BootExecute` 有启动风险，请只在虚拟机或可恢复的机器上使用，并保留快照/恢复介质。

升级或卸载前，如果 ntvsd init 仍在运行（NativeShell 阶段），先在 NativeShell 中执行 `C:\Windows\ntvsd\ntvsd.exe exit`；`exit` 会结束 Native 阶段，随后 Windows 继续启动，之后可在 Win32 中升级。卸载：

```powershell
.\install.ps1 -RegisterBoot -SessionExec 'C:\Windows\System32\native.exe'  # 重新安装/升级
.\uninstall.ps1            # 移除 ntvsd init 钩子，保留文件
.\uninstall.ps1 -RestoreBoot  # 同时恢复 boot-execute.original.txt 中的原始条目
.\uninstall.ps1 -Purge     # 移除钩子并删除 C:\Windows\ntvsd
```

安装后的目录：

```text
C:\Windows\ntvsd\
├─ ntvsd.exe
├─ units\                 ← 放 .service / .target
├─ run\                   ← init 锁文件
├─ docs\
├─ examples\
├─ README.md
├─ VERSION
└─ boot-execute.original.txt   ← 注册 BootExecute 时生成
```

从 0.1.0 升级时，如果旧 `units\default.target` 已存在但没有 `Session=`，安装器会拒绝覆盖并提示先补上该键（`Session=native-shell.service`）；补好后重新运行 `-RegisterBoot` 即可。

## 使用

Win32 进程不能启动 Native 映像。init 运行期间，可在 NativeShell 或其他 Native 进程中使用 CLI；CLI 不会在 init 不存在时自动启动新实例：

```text
C:\Windows\ntvsd\ntvsd.exe status
C:\Windows\ntvsd\ntvsd.exe list-unit-files
C:\Windows\ntvsd\ntvsd.exe enable hello.service
C:\Windows\ntvsd\ntvsd.exe start hello.target
C:\Windows\ntvsd\ntvsd.exe status hello.service
C:\Windows\ntvsd\ntvsd.exe is-active hello.service
C:\Windows\ntvsd\ntvsd.exe stop hello.target
C:\Windows\ntvsd\ntvsd.exe exit
```

`exit` 停止所有 unit（包括会话服务），结束 Native 阶段，让 `smss.exe` 继续启动 Win32。直接在 NativeShell 中输入 `exit` 也会结束会话服务，init 会自动完成同样的清理和交接。

> NativeShell v0.14.1 的行输入位置变量是 8 位 `CHAR`，输入超过 127 个字符的命令会被它截断/回绕。请尽量保持单条命令短（可用较短的 `--output` 路径，例如 `C:\t\out.txt`）。这不是 ntvsd 的限制。

CLI 的完整命令表、退出码与管道协议见 [docs/CLI.md](docs/CLI.md)。

### 在启动时启用的服务

`enable` 使用标记文件将服务挂到 target 的 `Wants=` / `Requires=` 闭包。例如：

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

之后重启，init 会在启动会话服务之前启动 `hello.service`。示例中的 `hello-native.exe` 是占位路径，发行包不包含该程序；请替换为自己构建的 Native 可执行文件。`C:\Windows\ntvsd\examples\units\` 中的示例不会被安装脚本复制到活动 `units\` 目录。

所有键、默认值、依赖、会话与停止语义见 [docs/UNITS.md](docs/UNITS.md)。

## 架构与行为要点

- **双角色单文件**：`ntvsd.exe init` 是阻塞式 Native 阶段 init；其余命令是 CLI。init 只由 `BootExecute` 启动，客户端打开 `\Device\NamedPipe\ntvsd` 连接它；找不到时报告 `init is not running` 并返回 3。
- **init 生命周期**：init 先启动 `default.target`，再启动 `Session=` 服务，之后才进入命令循环。会话结束且没有待重启时，init 设置结束标志、中断管道读取、停止全部 unit 并退出。
- **unit 加载**：每次处理命令前重新扫描 `C:\Windows\ntvsd\units`，合并 target 的 `.wants` / `.requires` 启用标记，并保留仍在运行的单元配置。
- **Native 校验**：在创建进程前读取 PE，要求 `Subsystem=1`、与当前架构一致、不是 DLL；`RtlCreateUserProcess` 返回后再次检查实际子系统。
- **进程启动**：使用 `RtlCreateProcessParameters` + `RtlCreateUserProcess` + `NtResumeThread`，工作目录默认 `C:\Windows\System32`，环境块为空（与 NativeShell 的行为一致）。
- **自动重启**：simple 服务退出后，由 init 轮询检测；`on-failure` 在非零退出码时重启，`always` 在成功或失败退出时都重启。轮询间隔与重启延迟不需要额外 timer 进程。
- **不管理 Win32**：init 在 Native 阶段末尾停止 Native unit 后退出，Win32 由 `smss.exe` 启动；`ntvsd.exe` 不会作为 Win32 服务留存。
- **无统一日志**：init 不捕获服务的 stdout/stderr，不写 journal。服务的可观测性由服务自身负责；CLI 只把命令响应写到启动画面，`--output FILE` 可额外写入调用者指定的文件。
- **状态仅驻留内存**：init 正常 `exit` 时会先停止所有活动单元再退出；被强杀或崩溃后不会接管遗留进程。没有跨 init 重启的状态持久化。

更完整的语义、启动流程与安全边界见 [docs/DESIGN.md](docs/DESIGN.md)。

## 已知限制

- 只支持 `.service`、`.target`；其他 unit 类型有意不实现。
- 它是 Native 阶段的服务 init，不是 Windows 的 PID 1 init：不启动 Win32 子系统、不管理登录会话或 Win32 服务、不接管 Windows 关机/重启，也不会收养或回收孤儿进程。
- 当前只跟踪直接创建的服务主进程；服务的子进程不会被自动枚举、终止或在会话交接时回收。
- 单元名、unit 文件文本、命令路径按 ASCII 处理；非 ASCII 路径/名称不在支持范围内。
- 每个服务只支持一个 `ExecStart`、一个 `ExecStop`；不支持环境变量、参数转义模板、`ExecStartPre/Post`、用户/组切换。
- 依赖排序是串行拓扑排序；`Requires=` / `Wants=` 默认还带有“依赖先于依赖者”的排序边，并允许 `Before=` / `After=` 补充边。这与 systemd 的“依赖与排序正交”略有不同，便于单线程 Native 实现获得确定性行为。
- 不支持 start rate limit；配置了 `Restart=always` / `on-failure` 且程序快速失败时，会按 `RestartSec=` 持续重启，包括会话服务（可能导致 Native 阶段一直不结束）。
- 会话配置错误时 init 会退出并让 Win32 继续启动；但如果会话本身一直不结束（或 `Restart=always` 不断重启它），Native 阶段会一直阻塞 Win32，这是设计行为，需要提前设计恢复手段。
- 修改 `BootExecute` 或会话/目标 unit 可能让系统停在 Native 阶段；请先在测试 VM 验证并保留快照或恢复介质。
- init 使用固定的安装路径 `C:\Windows\ntvsd\`；CLI 也只连接该 init 的管道。
- 命名管道使用默认安全描述符，面向受信任的本机启动环境；没有额外的 ACL 加固。
- x86 仅验证了构建产物格式，未在 x86 Native 环境运行；x64 已在 Windows 10 22H2 虚拟机测试。
- 没有统一的集成测试自动驱动脚本；VM 测试需要管理员安装、修改/恢复 `BootExecute` 并通过 NativeShell 交互执行。测试记录见 [docs/TESTING.md](docs/TESTING.md)。

## 文档与测试证据

- [docs/DESIGN.md](docs/DESIGN.md)：架构、init 生命周期、事务语义、启动集成、安全与限制
- [docs/UNITS.md](docs/UNITS.md)：service/target 文件格式、全部键与会话配置
- [docs/CLI.md](docs/CLI.md)：CLI、退出码、输出文件和 IPC 协议
- [docs/TESTING.md](docs/TESTING.md)：宿主机与 Windows 10 VM 验证记录、真实输出与服务轨迹
- [docs/CI.md](docs/CI.md)：GitHub Actions 构建、WDK 缓存、标签与 Release 发布规则
- [docs/test-evidence/](docs/test-evidence/)：最终回归的输出和进程事件轨迹
- [tests/units/](tests/units/)：用于 VM 回归的 `.service` / `.target` 夹具与 init 会话夹具

## 许可证

MIT，见 [LICENSE](LICENSE)。本项目以 `native-starter` 的构建骨架为起点，源码为 ntvsd 自行实现。
