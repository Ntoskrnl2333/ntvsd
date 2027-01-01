# ntvsd

Windows Native Mode 的轻量服务管理器。它运行在 Win32 子系统启动之前，只启动 Native 程序，以 systemd 的 unit 思路提供 **service** 与 **target** 两种概念；不提供 timer、socket、mount 或统一日志。

- 版本：`0.1.0`
- 安装目录：`C:\Windows\ntvsd\`
- 产物：`Subsystem=Native`、入口 `NtProcessStartup`、只导入 `ntdll.dll` 的 x64/x86 可执行文件
- 已在 Windows 10 Pro x64 虚拟机的 `BootExecute` / NativeShell v0.14.1 启动阶段实测
- GitHub Actions：自动测试/构建，`main` 发布正式 Release，`develop` 发布 Pre-release，见 [docs/CI.md](docs/CI.md)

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
| 启用 | `enable` / `disable` 使用 `WantedBy=` / `RequiredBy=` 生成链接标记文件；`boot` 启动 `default.target` |
| 原生性校验 | 启动前检查 PE `Subsystem=1`、架构匹配、非 DLL，只允许 Native 可执行文件 |
| 界面 | 单个 `ntvsd.exe` 既做常驻 supervisor，也做 CLI；客户端在 supervisor 不存在时按需拉起它 |
| 启动集成 | 可把 `C:\Windows\ntvsd\ntvsd.exe boot` 写入 `BootExecute`，在 NativeShell 之前启动 supervisor |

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

宿主侧单元解析器测试：

```powershell
pwsh scripts\test-host.ps1
```

当前基线为 118 项检查全部通过。测试服务 `tests\svc_stub.c` 是只用于 VM 集成的 Native 小程序，不随发行包安装。

## GitHub Actions CI 与发布

工作流位于 [`.github/workflows/ci.yml`](.github/workflows/ci.yml)：

- `push` 到 `main`：测试、构建、打包，并发布正式 Release，标签为 `v<version>`（版本号不变且标签已指向旧 commit 时使用 `v<version>+build.<run_number>`）。
- `push` 到 `develop`：同样测试/构建/打包，并发布 Pre-release，标签为 `v<version>-pre.<run_number>`。
- 面向 `main`/`develop` 的 PR 和 `workflow_dispatch` 只构建测试，不发布。
- 构建机为 `windows-2022`；流水线通过 `scripts\ci\setup-wdk.ps1` 自动下载并解包 WDK 7.1.0，并缓存到 `C:\WinDDK\7600.16385.1`。首次运行因下载约 620 MB ISO 会较慢。
- 发布资产：`ntvsd-<version>-x64.zip`、`ntvsd-<version>-x86.zip`、`SHA256SUMS.txt`。
- `<version>` 来自 `src\main.c` 的 `NTVSD_VERSION`；新正式版本请先递增它。
- `release` job 需要 `GITHUB_TOKEN` 具有 `contents: write`；工作流顶层默认只读，只有该 job 请求写权限。

完整规则、标签策略和仓库权限设置见 [docs/CI.md](docs/CI.md)。

## 安装

先打包：

```powershell
pwsh scripts\package.ps1
# 输出 dist\ntvsd-0.1.0-x64.zip、dist\ntvsd-0.1.0-x86.zip 与 dist\SHA256SUMS.txt
```

在目标 Windows 的解压目录中，以管理员身份运行 PowerShell：

```powershell
.\install.ps1 -RegisterBoot
```

安装脚本会：

1. 把 `ntvsd.exe`、文档和示例复制到 `C:\Windows\ntvsd\`；
2. 创建 `units`、`run` 目录，保留已有的 `units`；
3. 使用 `-RegisterBoot` 时，把 `C:\Windows\ntvsd\ntvsd.exe boot` 插入 `BootExecute` 中第一个非 `autocheck` 条目之前（通常即 NativeShell 之前），并保留原有条目。

不传 `-RegisterBoot` 时不会修改启动项。`BootExecute` 会顺序阻塞执行；NativeShell 是交互式的，所以 ntvsd 的启动钩子必须放在它前面才能自动启动。修改 `BootExecute` 有启动风险，请只在虚拟机或可恢复的机器上使用。

升级或卸载前，如果 supervisor 正在运行，先在 NativeShell 中执行 `C:\Windows\ntvsd\ntvsd.exe exit` 停止它；否则安装脚本会拒绝覆盖正在使用的文件。卸载：

```powershell
.\uninstall.ps1          # 只移除 BootExecute 钩子，保留文件
.\uninstall.ps1 -Purge   # 同时删除 C:\Windows\ntvsd
```

安装后的目录：

```text
C:\Windows\ntvsd\
├─ ntvsd.exe
├─ units\                 ← 放 .service / .target
├─ run\                   ← supervisor 锁文件
├─ docs\
├─ examples\
├─ README.md
└─ boot-execute.original.txt   ← 注册 BootExecute 钩子时生成
```

## 使用

Win32 进程不能启动 Native 映像。程序需要从 NativeShell 或其他 Native 进程运行。下面是 NativeShell 中的典型命令：

```text
C:\Windows\ntvsd\ntvsd.exe list-unit-files
C:\Windows\ntvsd\ntvsd.exe enable hello.service
C:\Windows\ntvsd\ntvsd.exe start hello.target
C:\Windows\ntvsd\ntvsd.exe status hello.service
C:\Windows\ntvsd\ntvsd.exe is-active hello.service
C:\Windows\ntvsd\ntvsd.exe stop hello.target
C:\Windows\ntvsd\ntvsd.exe exit
```

> NativeShell v0.14.1 的行输入位置变量是 8 位 `CHAR`，输入超过 127 个字符的命令会被它截断/回绕。请尽量保持单条命令短（可用较短的 `--output` 路径，例如 `C:\t\out.txt`）。这不是 ntvsd 的限制。

CLI 的完整命令表、退出码与管道协议见 [docs/CLI.md](docs/CLI.md)。

### unit 示例

`C:\Windows\ntvsd\units\hello.service`：

```ini
[Unit]
Description=Hello native service

[Service]
Type=simple
ExecStart=C:\Windows\ntvsd\bin\hello-native.exe
Restart=on-failure
RestartSec=1s

[Install]
WantedBy=hello.target
```

`C:\Windows\ntvsd\units\hello.target`：

```ini
[Unit]
Description=Hello service group
Wants=hello.service
After=hello.service
```

示例中的 `C:\Windows\ntvsd\bin\hello-native.exe` 是占位路径，发行包不包含该程序；请替换为自己构建的 Native 可执行文件。`C:\Windows\ntvsd\examples\units\` 中的示例不会被安装脚本复制到活动 `units\` 目录。

所有键、默认值、依赖与停止语义见 [docs/UNITS.md](docs/UNITS.md)。

## 架构与行为要点

- **双角色单文件**：`ntvsd.exe --daemon` 是常驻 supervisor；其余参数是客户端。客户端打开 `\Device\NamedPipe\ntvsd`，必要时用 `RtlCreateUserProcess` 启动 `C:\Windows\ntvsd\ntvsd.exe --daemon` 后重试。
- **unit 加载**：每次处理命令前重新扫描 `C:\Windows\ntvsd\units`，合并 target 的 `.wants` / `.requires` 启用标记，并保留仍在运行的单元配置。
- **Native 校验**：在创建进程前读取 PE，要求 `Subsystem=1`、与当前架构一致、不是 DLL；`RtlCreateUserProcess` 返回后再次检查实际子系统。
- **进程启动**：使用 `RtlCreateProcessParameters` + `RtlCreateUserProcess` + `NtResumeThread`，工作目录默认 `C:\Windows\System32`，环境块为空（与 NativeShell 的行为一致）。
- **自动重启**：simple 服务退出后，由 supervisor 轮询检测；`on-failure` 在非零退出码时重启，`always` 在成功或失败退出时都重启。轮询间隔与重启延迟不需要额外 timer 进程。
- **无统一日志**：supervisor 不捕获服务的 stdout/stderr，不写 journal。服务的可观测性由服务自身负责；CLI 只把命令响应写到启动画面，`--output FILE` 可额外写入调用者指定的文件。
- **状态仅驻留内存**：supervisor 正常 `exit` 时会先停止所有活动单元再退出；被强杀或崩溃后不会接管遗留进程。没有跨 supervisor 重启的状态持久化。

更完整的语义、启动流程与安全边界见 [docs/DESIGN.md](docs/DESIGN.md)。

## 已知限制

- 只支持 `.service`、`.target`；其他 unit 类型有意不实现。
- 单元名、unit 文件文本、命令路径按 ASCII 处理；非 ASCII 路径/名称不在支持范围内。
- 每个服务只支持一个 `ExecStart`、一个 `ExecStop`；不支持环境变量、参数转义模板、`ExecStartPre/Post`、用户/组切换。
- 依赖排序是串行拓扑排序；`Requires=` / `Wants=` 默认还带有“依赖先于依赖者”的排序边，并允许 `Before=` / `After=` 补充边。这与 systemd 的“依赖与排序正交”略有不同，便于单线程 Native 实现获得确定性行为。
- 不支持 systemd 的 start rate limit；配置了 `Restart=always` / `on-failure` 且程序快速失败时，会按 `RestartSec=` 持续重启。
- 停止进程使用 `NtTerminateProcess`；不会自动枚举或终止服务自己创建的子进程。
- supervisor 使用固定的安装路径 `C:\Windows\ntvsd\`，不能在任意目录下运行后自动按相对路径定位自身。
- 命名管道使用默认安全描述符，面向受信任的本机启动环境；没有额外的 ACL 加固。
- x86 仅验证了构建产物格式，未在 x86 Native 环境运行；x64 已在 Windows 10 22H2 虚拟机测试。
- 没有统一的集成测试自动驱动脚本；VM 测试需要管理员安装、修改/恢复 `BootExecute` 并通过 NativeShell 交互执行。测试记录见 [docs/TESTING.md](docs/TESTING.md)。

## 文档与测试证据

- [docs/DESIGN.md](docs/DESIGN.md)：架构、事务语义、启动集成、安全与限制
- [docs/UNITS.md](docs/UNITS.md)：service/target 文件格式与全部键
- [docs/CLI.md](docs/CLI.md)：CLI、退出码、输出文件和 IPC 协议
- [docs/TESTING.md](docs/TESTING.md)：宿主机与 Windows 10 VM 验证记录、真实输出与服务轨迹
- [docs/CI.md](docs/CI.md)：GitHub Actions 构建、WDK 缓存、标签与 Release 发布规则
- [docs/test-evidence/](docs/test-evidence/)：最终回归的输出和进程事件轨迹
- [tests/units/](tests/units/)：24 个用于 VM 回归的 `.service` / `.target` 夹具

## 许可证

MIT，见 [LICENSE](LICENSE)。本项目以 `native-starter` 的构建骨架为起点，源码为 ntvsd 自行实现。
