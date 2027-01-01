# 测试记录

本次记录覆盖“引导器创建常驻副本后立即退出”、Win32 并行、持久化日志，以及 VM 中卸载 NativeShell 的最终状态。证据文件位于 [docs/test-evidence/](test-evidence/)，原始时间戳来自 VM 时钟（2027-01-01，UTC+08:00）。

## 1. 环境

| 项目 | 值 |
| --- | --- |
| 宿主机 | Windows，Visual Studio 2022 Community MSVC，WDK 7.1.0（`C:\WinDDK\7600.16385.1`） |
| 虚拟机 | Windows 10 Pro x64 22H2（build 19045），VMware Workstation；4 vCPU / 4 GiB，NAT 网卡 |
| 测试通道 | VMware VNC `127.0.0.1:5910` 截图/键入；Win32 管理员 PowerShell；`vmrun` 冷启动/关机 |
| 测试服务 | `tests/svc_stub.c` 编译的 Native x64 `svc_stub.exe`，向 `C:\Windows\ntvsd\testrun\trace.txt` 追加 START/EXIT 事件 |
| 最终 BootExecute | `autocheck autochk *`、`C:\Windows\ntvsd\ntvsd.exe init` |
| 最终 NativeShell 状态 | `C:\Windows\System32\native.exe` 不存在；无 `native-shell.service`；`units\` 为空 |

VM 原先安装过 NativeShell v0.14.1。本轮自守护化测试完成后，为了验证 CLI 在 Native 阶段临时加回过 NativeShell；该测试夹具及其启动项随后已删除，最终状态见第 6 节。交付代码和安装器不再启动、配置或依赖 NativeShell。

## 2. 构建与离线检查

| 检查 | 结果 |
| --- | --- |
| `pwsh scripts\test-host.ps1` | `118 checks, 0 failures` |
| x64 构建 | `Subsystem=Native`、`Machine=0x8664`、仅导入 `ntdll.dll` |
| x86 构建 | `Subsystem=Native`、`Machine=0x014C`、仅导入 `ntdll.dll` |
| 最终 x64 `build\x64\ntvsd.exe` SHA-256 | `F5319383F258309E10B2DC7E8CCD01476AD7FD2E9B66087D8B211546ECF8B811` |
| 最终 x86 `build\x86\ntvsd.exe` SHA-256 | `5BBAC2E99D158067820F1E4DD4D41066594E4C0C2AC29C243B21CDCBD8A6C81C` |
| 版本来源 | 根目录 `VERSION` 为 `0.2.0`；构建生成 `build\generated\ntvsd_version.h` |
| 最终打包 | `scripts\package.ps1 -SkipBuild` 生成 x64、x86 与 `SHA256SUMS.txt`；按校验文件重新计算两个 zip 的 SHA-256，均一致 |

测试夹具中已删除 `native-shell.service`，并移除 `default.target` 的 session 配置。测试构建宿主机与最终二进制哈希见上；MSVC 生成物包含 PE 时间戳/PDB 信息，后续重新构建可能得到不同哈希，发布资产应以随包 `SHA256SUMS.txt` 为准。

## 3. 自守护化与 Win32 并行

### 3.1 启动配置

自守护化构建的 x64 SHA-256 为 `AD00FA5CE03233A119F56C49AE32B02052A43BD8A3F05CACEF05064A318024BE`（日志时间本地化之前的构建）。[fork-prep.txt](test-evidence/fork-prep.txt) 记录：

- `BOOT_BEFORE` 与 `BOOT_AFTER` 都只有 `autocheck autochk *` 和 `C:\Windows\ntvsd\ntvsd.exe init`；
- `units\` 含 `default.target`、`boot-mark.service`、`boot-hold.service`，没有 `native-shell.service`；
- `default.target` 为 `[Unit]` / `Description=Native boot target (fork test)` / `Wants=boot-mark.service boot-hold.service` / `After=boot-mark.service boot-hold.service`；
- 安装的是 `AD00FA5C...`，测试前 `NTVSD_PROCESSES=0`。

`boot-mark.service` 是约 200 ms 的 oneshot；`boot-hold.service` 是 `Type=simple` 的常驻进程，带 `ExecStop=` 和 `Restart=on-failure`，并在测试中保持运行。

### 3.2 冷启动后的进程观察

冷启动并等待 Win32 桌面出现，然后在 Win32 管理员 PowerShell 中检查，见 [fork-verify.txt](test-evidence/fork-verify.txt)：

```text
SESSION_ID=1
OS=Microsoft Windows NT 10.0.19045.0
ELEVATED=True
BOOT_EXECUTE=autocheck autochk * | C:\Windows\ntvsd\ntvsd.exe init
MATCHING_PROCESSES=2
PROCESS=ntvsd.exe PID=424 PPID=416 CMD="C:\Windows\ntvsd\ntvsd.exe" --resident
PROCESS=svc_stub.exe PID=492 PPID=424 CMD=C:\Windows\ntvsd\bin\svc_stub.exe --name boot-hold --trace ...
RESIDENT_COUNT=1
LAUNCHER_COUNT=0
RESIDENT_PID=424 PARENT_PID=416 PARENT_EXISTS=False
TRACE=START boot-mark pid=432
TRACE=EXIT boot-mark code=0
TRACE=START boot-hold pid=492
```

结论：

- 系统已经进入 Win32（`SESSION_ID=1`、`OS=Windows NT 10.0.19045.0`）；
- 只剩一个带 `--resident` 的 ntvsd，作为 BootExecute 运行的短命引导器已经退出（`LAUNCHER_COUNT=0`），其父 PID 416 已不存在；
- `boot-mark.service` 已作为 oneshot 成功结束，`boot-hold.service` 仍以 child of resident 的身份运行。Native 服务生命周期跨过了 Win32 启动，没有被引导器退出或 Parent 返回终止；
- 该观察证明引导器没有等待 `default.target` 或服务结束。父进程退出时目标已启动是由上述 trace 观察到的结果，代码本身并不等待该结果，因此启动排序或时间关系不能仅凭此断言。

## 4. CLI、命名管道与临时 NativeShell 测试夹具

### 4.1 Win32 无法连接默认管道

在 AD00 构建、Win32 会话 1、管理员 PowerShell 中检查命名管道，见 [pipe-access.txt](test-evidence/pipe-access.txt)：

```text
PIPES=ntvsd
PIPE_COUNT=1
CONNECT_ERROR=None ... System.UnauthorizedAccessException ...
CONNECT_ERROR=Asynchronous ... System.UnauthorizedAccessException ...
```

即 Win32 能看到 `\\.\pipe\ntvsd`，但 `NamedPipeClientStream.Connect` 返回“对路径的访问被拒绝”。管道由 SYSTEM 上下文的 supervisor 以系统默认安全描述符创建；这不是管道不存在或 supervisor 未运行。`fork-verify.txt` 中的 `PIPE_ERROR` 只是同一连接失败的编码损坏记录，清晰的异常类型见 `pipe-access.txt`。

由此，最终 VM 在 Win32 阶段没有受支持的管理客户端：要执行 `exit` 需要自备 Native 客户端；没有客户端时只能在 Win32 强制结束 `ntvsd`（这会跳过 `ExecStop=`）。

### 4.2 一次性 Native test client

为了验证命令协议，在 AD00 构建上临时把 `native Hello World!` 加回 `BootExecute`，只把 NativeShell 当成 Native 阶段的测试客户端。下面的截图（[cli-temporary-native-shell.png](images/cli-temporary-native-shell.png)）记录了这一次测试，**不是交付启动配置**：

```text
ntvsd init: resident supervisor started (pid 424).
Native Shell v0.14.1 x64
...
C:\Windows\ntvsd\ntvsd.exe ping
pong
C:\Windows\ntvsd\ntvsd.exe status
ntvsd supervisor: running
units loaded: 3
...
boot-hold.service   active (running)   448
boot-mark.service   inactive           -
default.target      active             -
```

- Native 客户端执行 `ping` 得到 `pong`；`status` 显示新的 `ntvsd supervisor: running` 摘要、3 个 unit 和活动服务 PID。
- 这是在 AD00 构建上的测试，不是最终 F531 构建；NativeShell 不由 ntvsd 启动或管理，加它只用于在早期 Native 阶段调用 CLI。
- 用户随后退出了 NativeShell；清理记录显示 ntvsd 仍需要被停止（`NTVSD_BEFORE=424`），说明 shell 退出不会结束 supervisor。
- **`ntvsd.exe exit` / `manager-exit` 的最终 VM 端到端路径未完成复验**：Win32 连接被拒绝，临时客户端测试中也没有留下一次成功的 CLI exit 证据。停止逻辑属于已有 manager 代码，但本轮不能把它记作通过。同样，`command:` 日志记录路径没有通过最终 CLI 调用实测；已验证的是启动、目标/服务事件和最终空载启动的日志。

## 5. 持久化日志

### 5.1 带测试服务的启动

最终 F531 构建安装后，放入三个测试 unit，删除旧 `C:\Windows\ntvsd\logs\ntvsd.log`，冷启动。Win32 中检查到 `ntvsd.exe --resident`（PID 424）仍存活，父 PID 416 不存在，`svc_stub.exe`（PID 488）为 `boot-hold.service`；日志目录存在，记录共 10 行。启动日志摘录如下（同次验证的文本输出；原始文件在后续清理中删除，最终空载日志另见 5.2）：

```text
2027-01-01 13:41:45.367 init: launched resident supervisor (pid 424)
2027-01-01 13:41:45.367 supervisor: starting resident
2027-01-01 13:41:45.367 supervisor: instance lock acquired
2027-01-01 13:41:45.367 supervisor: loaded 3 units
2027-01-01 13:41:45.367 supervisor: starting default.target
2027-01-01 13:41:45.605 service boot-mark.service: oneshot exited with status 0
2027-01-01 13:41:46.417 service boot-hold.service: started (pid 488)
2027-01-01 13:41:46.417 target default.target: active
2027-01-01 13:41:46.417 supervisor: default.target start rc=0
2027-01-01 13:41:46.417 supervisor: command loop ready
```

观察到：

- 日志从 `init` 记录启动子进程，一直覆盖 supervisor 锁、unit 数量、`default.target`、oneshot 状态、simple 服务 PID、target active 和命令循环就绪；
- 时间戳为本地时间 13:41（VM 时区 UTC+08:00），与 Win32 检查时的本地时间一致；日志转换链为 `NtQuerySystemTime` → `RtlSystemTimeToLocalTime` → `RtlTimeToTimeFields`；
- 服务 PID 488 能在日志中对应到进程检查中的 `svc_stub.exe`；PID 424 对应常驻 ntvsd。

### 5.2 最终空载启动

清理所有测试 unit、删除日志文件并冷启动后，最终状态只有一个常驻 supervisor、没有服务、没有目标。完整日志见 [final-ntvsd-log.txt](test-evidence/final-ntvsd-log.txt)：

```text
2027-01-01 13:45:39.349 init: launched resident supervisor (pid 420)
2027-01-01 13:45:39.368 supervisor: starting resident
2027-01-01 13:45:39.368 supervisor: instance lock acquired
2027-01-01 13:45:39.368 supervisor: loaded 0 units
2027-01-01 13:45:39.558 supervisor: started without default.target
2027-01-01 13:45:39.558 supervisor: command loop ready
```

[final-log-verify.txt](test-evidence/final-log-verify.txt) 同时记录：`LOG_EXISTS=True`、`LOG_BYTES=361`、`LOG_LINE_COUNT=6`、`UNITS=`、`RESIDENT_COUNT=1`、`LAUNCHER_COUNT=0`、`PARENT_EXISTS=False`。这验证了没有 `default.target` 时 supervisor 仍保持驻留，并且日志可读、追加内容为本地时间。

日志的自动轮转、大小上限、长消息截断边界、并发多客户端下命令日志的完整性以及写入失败（如卷只读/配额耗尽）没有在 VM 中逐项验证；实现和限制见 [DESIGN.md](DESIGN.md#13-调试日志)。

## 6. 卸载 NativeShell 与最终干净状态

### 6.1 移除启动项、可执行文件和旧会话 unit

临时 CLI 测试结束后，清理脚本调用安装器接管 `BootExecute`，并删除 NativeShell 文件与测试夹具。记录见 [native-shell-removal.txt](test-evidence/native-shell-removal.txt)：

```text
BOOT_BEFORE=autocheck autochk * | C:\Windows\ntvsd\ntvsd.exe init | native Hello World!
NTVSD_BEFORE=424
STUB_BEFORE=448
TRACE_BEFORE=START boot-mark pid=432 || EXIT boot-mark code=0 || START boot-hold pid=448
NATIVE_FILES_BEFORE=native.exe
REMOVED=C:\Windows\System32\native.exe
NATIVE_FILES_AFTER=
REMOVED_UNIT=boot-mark.service
REMOVED_UNIT=boot-hold.service
REMOVED_UNIT=default.target
REMOVED_BACKUP=boot-execute.original.txt
BOOT_AFTER=autocheck autochk * | C:\Windows\ntvsd\ntvsd.exe init
UNITS_AFTER=
NTVSD_SHA256=AD00FA5CE03233A119F56C49AE32B02052A43BD8A3F05CACEF05064A318024BE
NTVSD_PROCESSES=0
TESTRUN_EXISTS=False
STUB_EXISTS=False
CLEANUP_OK
```

- `BootExecute` 中的 `native Hello World!` 被移除；最终只保留 autocheck 与 `ntvsd.exe init`。
- `C:\Windows\System32\native.exe` 从存在变为不存在。安装器自身不会自动删除这个文件；这一步由清理脚本显式执行。
- 旧会话 unit、测试 `default.target`、`boot-mark.service`、`boot-hold.service`、测试 stub、trace 目录和原始 BootExecute 备份均被清理。
- 清理前 ntvsd 仍在运行，脚本先强制停止它（`NTVSD_PROCESSES=0`），所以这次不是通过 `exit` 优雅停止的。

### 6.2 最终 F531 空载状态

最终测试前还检查了 F531 的干净状态，见 [final-clean-state.txt](test-evidence/final-clean-state.txt)：`BOOT_AFTER` 只有 init，`UNITS_AFTER=`，`NATIVE_EXE_EXISTS=False`，`NTVSD_PROCESSES=0`（为了冷启动主动停止），`LOG_EXISTS=False`（主动删除日志）。随后冷启动得到 [final-log-verify.txt](test-evidence/final-log-verify.txt)：

```text
BOOT_EXECUTE=autocheck autochk * | C:\Windows\ntvsd\ntvsd.exe init
NTVSD_SHA256=F5319383F258309E10B2DC7E8CCD01476AD7FD2E9B66087D8B211546ECF8B811
NATIVE_EXE_EXISTS=False
PROCESS=ntvsd.exe PID=420 PPID=412 CMD="C:\Windows\ntvsd\ntvsd.exe" --resident
RESIDENT_COUNT=1
LAUNCHER_COUNT=0
RESIDENT_PID=420 PARENT_PID=412 PARENT_EXISTS=False
UNITS=
LOG_EXISTS=True
```

最终 VM 状态：Win32 已启动；没有 NativeShell 可执行文件、没有 `native-shell.service`、没有测试 unit；常驻 ntvsd 在 Win32 阶段继续运行并写日志。`docs`、`README.md` 等文档的后续更新不改变此二进制、unit 目录或启动项。

## 7. 安装器与卸载器的实际覆盖

- 最终 F531 包中的 `install.ps1 -RegisterBoot` 在 VM 的 Windows PowerShell 5.1 中实际执行，见 [log-test-prep.txt](test-evidence/log-test-prep.txt)：结果为 `BOOT_AFTER=autocheck autochk * | C:\Windows\ntvsd\ntvsd.exe init`、`NTVSD_SHA256=F531...`、`NATIVE_EXE_EXISTS=False`、`LOG_DIR_EXISTS=True`、`NTVSD_PROCESSES=0`。
- 安装器在 NativeShell 启动项存在时接管 BootExecute 的路径由清理记录间接覆盖（第 6.1 节）；`native.exe` 的删除是清理脚本显式完成的。
- 安装器只声明 `SourceDir` 与 `RegisterBoot` 两个参数，不再接受或生成 `SessionExec` / 会话配置；unit 解析器不再识别 `Session=` 由宿主测试覆盖。旧 `Session=` 与 `native-shell.service` 的警告分支没有单独在 VM 中逐项核对。
- 更新后的 `uninstall.ps1` 的 `-RestoreBoot` 与 `-Purge` 本轮**没有在 VM 中执行**；上文第 6 节是手工清理脚本，不是卸载器的端到端测试。
- 安装器检测到 `ntvsd` 正在运行时拒绝安装的分支没有单独在 VM 中触发；最终安装前脚本主动停止了旧进程。

## 8. 0.1.0 历史回归

在改为自守护模型之前，0.1.0 的 supervisor 在同一个 VM 上完成了 19 项单元语义回归，覆盖依赖排序、target 启停与共享服务、`Requires=` 停止传播、restart、自动重启、oneshot、`ExecStop=` 超时、冲突、错误处理、enable/disable 和 CLI。旧截图/轨迹仍保留在 `docs/images` 与 `docs/test-evidence`。

本次自守护化修改影响了启动生命周期、session 删除和日志，但没有重跑全部 19 项。本轮实际重新覆盖的是：`default.target` 依赖闭包、oneshot、simple 启动、服务在 Win32 后继续存活、无目标空闲启动、日志和 NativeShell 卸载。`Restart=`、`ExecStop=`、停止传播、restart、enable/disable、冲突与失败分支在本轮 VM 中没有单独复验，不能把 0.1.0 的结果当作当前版本的完整回归。

旧记录：[final-state.txt](test-evidence/final-state.txt)、`images/final-clean-boot.png`、`images/final-smoke.png`（均对应 0.1.0，仅作历史）。

## 9. 未覆盖或仅部分覆盖

- x86 只做了构建、PE 与导入验证，未在 x86 Native Windows 上运行。
- `init` 创建 `--resident` 子进程失败的路径没有在 VM 中诱导失败；代码会写日志/启动画面并返回 0。
- `default.target` 启动部分失败、子进程因锁冲突或初始加载失败而退出的路径没有做逐项 VM 压测；空载（目标不存在）与正常目标启动已覆盖。
- 最终的 `ntvsd.exe exit` / `manager-exit` 未通过 CLI 端到端复验；`command:` 日志行和停止事务也没有最终 CLI 实测。运行中 supervisor 在 VM 中是通过强制停止来清理的。
- 最终构建上的 `stop`/`restart`、`ExecStop=`、`Restart=` 自动重启、停止传播、`ExecStop=` 超时、非 Native 拒绝等管理语义没有在新架构上逐项重跑。
- 没有自动日志轮转、日志级别、错误输出捕获；写入失败和超大响应截断没有专项测试。
- Win32 管理员连接命名管道被拒绝；没有测试其他 DACL、其他用户上下文或自备 Native 管理客户端的权限边界。
- 多客户端并发、恶意请求、长时间稳定性、在高负载下父进程返回延迟、关机通知、服务派生子进程清理均未做压力测试。
- `uninstall.ps1 -RestoreBoot` / `-Purge`、运行中安装拒绝、旧 session 警告没有在最终 VM 中实际执行/逐项核对。

## 10. 复现提示

宿主机：

```powershell
pwsh scripts\test-host.ps1
pwsh scripts\build.ps1 -Architecture all
pwsh scripts\package.ps1 -SkipBuild
```

VM：

- 安装器/卸载器和 `BootExecute` 修改需要管理员 PowerShell；Native init 阶段可用 VNC 或物理键盘观察。
- 测试夹具为 `tests/units/boot-mark.service`、`tests/units/boot-hold.service` 与 `tests/units/default.target`；测试时在 `default.target` 中 `Wants=` 这两个服务，并将 `svc_stub.exe` 放到 `C:\Windows\ntvsd\bin\`、trace 目录设为 `C:\Windows\ntvsd\testrun\`（二者不在发行包中）。
- 修改 `BootExecute` 前请创建 VM 快照或保留 WinRE 恢复手段。引导器现在不会等待服务或会话，但损坏的钩子二进制仍可能影响早期启动。若需要从 Win32 停止 supervisor，且没有自备 Native 客户端，只能强制结束 `ntvsd` 并自行清理遗留服务。
