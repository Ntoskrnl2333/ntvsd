# 测试记录

本文保留 0.2.0 的“引导器创建常驻副本后立即退出”、Win32 并行、持久化日志和 NativeShell 卸载历史证据，并新增 0.3.0 的问题修复与 Win32 CLI 回归。证据文件位于 [docs/test-evidence/](test-evidence/)；0.3.0 记录的 VM 时间为 2027-01-02（UTC+08:00）。这些记录产生于 `VERSION` / `VERSION.pre` 拆分之前，文中的“版本来源”指当时的单一 `VERSION` 文件；拆分时正式版为 `0.3.0`，预发布版由 `VERSION.pre` 提供，当前版本以根目录的两个版本文件为准。

## 0. 0.3.0 回归

### 0.1 离线检查

| 检查 | 结果 |
| --- | --- |
| `pwsh scripts\test-host.ps1` | `118 checks, 0 failures` |
| x64 `build\x64\ntvsd.exe` | `Subsystem=Native`、仅导入 `ntdll.dll`，62464 字节；SHA-256 `CD67F4B53764414EB281C35EE55EF13701B278739A276BE2A808C4305157F192` |
| x86 `build\x86\ntvsd.exe` | `Subsystem=Native`、仅导入 `ntdll.dll`，52224 字节；SHA-256 `51243D9769F933617AEEB2FED21FF5E316BB5A4532F54D3C3345ECA5666CED97` |
| x64 `build\x64\ntvsdctl.exe` | `Subsystem=Windows` 控制台，163840 字节；SHA-256 `B06B5730E0B8E956B9849B2F703BAEF9AC5A4791E1D194E4628624989BFA9383` |
| x86 `build\x86\ntvsdctl.exe` | `Subsystem=Windows` 控制台，134656 字节；SHA-256 `EECB16924B595FEF94666FB278C484242B63A6B9F24CC0460AE39B4EA4830104` |
| 版本来源 | 根目录 `VERSION` 为 `0.3.0`；构建生成 `build\generated\ntvsd_version.h` |
| 打包 | `scripts\package.ps1 -SkipBuild` 生成 `ntvsd-0.3.0-x64.zip`、`ntvsd-0.3.0-x86.zip` 与 `SHA256SUMS.txt`；两个 zip 都包含匹配架构的 `ntvsd.exe` 与 `ntvsdctl.exe`，`SHA256SUMS.txt` 与实际文件一致 |

宿主机还实际运行了 `build\x64\ntvsdctl.exe version`（输出 `ntvsdctl 0.3.0`，退出码 0）、`help`（退出码 0）、未知命令（退出码 2）和 `ping`（无 supervisor 时约 3.24 秒后输出 `supervisor is not running.`，退出码 3）。

### 0.2 VM 安装与冷启动

VM 使用 Windows 10 19045 x64、管理员 Win32 PowerShell；把新包 `ntvsd-0.3.0-x64.zip` 展开后执行 `install.ps1 -RegisterBoot`。见 [win32-cli-setup.txt](test-evidence/win32-cli-setup.txt)：

```text
INSTALLED_EXE_SHA256=CD67F4B53764414EB281C35EE55EF13701B278739A276BE2A808C4305157F192
INSTALLED_CTL_SHA256=B06B5730E0B8E956B9849B2F703BAEF9AC5A4791E1D194E4628624989BFA9383
BOOT_AFTER=autocheck autochk * | C:\Windows\ntvsd\ntvsd.exe init
VERSION_FILE=0.3.0
```

测试单元包含 `default.target`（Wants `probe-path.service`）、`probe-path.service`（simple，运行带 `--image-path-out` 的 `svc_stub.exe`）、`good.target`、`enable-test.service`（`WantedBy=good.target missing.target`）、`enable-ok.service`（`WantedBy=good.target`），以及一个手工放置的 `ghost.target.wants\enable-test.service` 残留标记。冷启动后由 [win32-cli-verify.txt](test-evidence/win32-cli-verify.txt) 验证：

- `NTVSD_SHA256=CD67...`、`NTVSDCTL_SHA256=B06B...`、`VERSION=0.3.0`；`NATIVE_EXE_EXISTS=False`；`BOOT_EXECUTE=autocheck autochk * | C:\Windows\ntvsd\ntvsd.exe init`。
- 只剩一个 `--resident` supervisor：`RESIDENT_COUNT=1`、`LAUNCHER_COUNT=0`、`RESIDENT_PID=432 PARENT_PID=424 PARENT_EXISTS=False`；`probe-path.service` 作为子进程运行。
- **PEB 映像路径修复**：`IMAGE_PATH_NAME=C:\Windows\ntvsd\bin\svc_stub.exe`。子进程 PEB 的 `ProcessParameters->ImagePathName` 现在是完整 DOS 路径，而不是裸文件名 `svc_stub.exe`。
- 非管理员 Win32 PowerShell 中运行 `ntvsdctl.exe ping` 得到 `ntvsdctl: access denied; run elevated (Administrators group).`；截图见 [win32-cli-access-denied.png](images/win32-cli-access-denied.png)。

### 0.3 Win32 CLI 与语义回归

在提升后的 Win32 PowerShell 中通过 `ntvsdctl.exe` 实际执行（完整输出见 [win32-cli-verify.txt](test-evidence/win32-cli-verify.txt)）：

| 测试 | 结果 |
| --- | --- |
| `ntvsdctl ping` | 退出码 0，`pong` |
| `ntvsdctl status` | 退出码 0，显示 `ntvsd supervisor: running` 和 5 个 unit；`probe-path.service` 为 `active (running)` |
| `ntvsdctl start` / `stop` / `restart`（无 unit） | 均为退出码 2，正文 `At least one unit name is required.` |
| `ntvsdctl enable enable-test.service`（一个目标缺失） | 退出码 1，`Target missing.target is not installed.`；`GOOD_MARKER_AFTER_PARTIAL=False`，没有留下部分启用标记 |
| `ntvsdctl enable enable-ok.service` | 退出码 0，创建 `good.target.wants\enable-ok.service`；`is-enabled` 返回 `enabled` |
| `ntvsdctl disable enable-test.service`（仅有扫描发现的外来标记） | 退出码 0，输出 `Removed enable link ghost.target.wants -> enable-test.service` 和 `Disabled enable-test.service.`，没有误报 `not enabled`；标记已删除 |
| `ntvsdctl --output ... status` | 退出码 0，响应正文同时写入输出文件（528 字节） |
| `ntvsdctl stop` / `start` / `stop` probe-path.service | 退出码均 0；`svc_stub.exe` 数量依次为 0 / 1 / 0 |
| `ntvsdctl exit` | 退出码 0，正文显示停止全部 unit 并退出；`NTVSD_AFTER_EXIT=0`、`STUB_AFTER_EXIT=0` |
| `command:` 日志 | `LOG_COMMAND_LINES=15`，日志尾行包含 `command: START/STOP probe-path.service -> 0` |

### 0.4 停止传播队列压力回归

为了验证多个 target 共享依赖时停止传播队列不会因重复项挤占容量，准备 8 个 target（`qa01.target`..`qa08.target`）各 `Wants=` 同样的 16 个 simple 服务，第 9 个 target（`qa09.target`）`Wants=unique-svc.service`；`default.target` 拉起这 9 个 target。共加载 27 个 unit，见 [queue-setup.txt](test-evidence/queue-setup.txt)。

冷启动后 [verify-queue.txt](test-evidence/verify-queue.txt) 记录：

- `STUB_BEFORE_STOP=17`，`unique-svc.service` 与 `stress01.service` 的 `is-active` 均为 0 / `active`；`status` 显示 9 个 target 和 17 个服务均为活动状态。
- `ntvsdctl stop qa01.target ... qa09.target` 退出码 0，逐项停止 9 个 target 和全部 17 个服务。
- `STUB_AFTER_STOP=0`；`unique-svc.service`、`stress01.service`、`qa09.target` 的 `is-active` 均返回 3 / `inactive`；`status` 中这些 unit 全部为 `inactive`。
- 随后的 `ntvsdctl exit` 返回 0，`NTVSD_AFTER_EXIT=0`、`STUB_AFTER_EXIT=0`。

### 0.5 清理与当前 VM 状态

测试结束后通过管理员 PowerShell 清理测试单元、`bin\svc_stub.exe`、`testrun`、临时脚本和日志文件，见 [cleanup-0.3.0.txt](test-evidence/cleanup-0.3.0.txt)：`BOOT_AFTER` 仍只有 autocheck 与 `ntvsd.exe init`，`UNITS_AFTER=`，`NATIVE_EXE_EXISTS=False`，`NTVSD_PROCESSES=0`，`VERSION_FILE=0.3.0`。VM 随后关机。

0.3.0 未覆盖：x86 未在 x86 Windows 实际运行；`uninstall.ps1 -RestoreBoot` / `-Purge`、运行中安装拒绝、`restart`、`ExecStop=`、`Restart=` 自动重启、冲突/失败分支、关机通知仍未在 0.3.0 上逐项重跑。

以下第 1–10 节保留 0.2.0 的历史验证记录；当前版本的结论以本节为准。

## 1. 0.2.0 历史环境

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

## 4. 0.2.0 CLI、命名管道与临时 NativeShell 测试夹具

### 4.1 Win32 无法连接默认管道

在 AD00 构建、Win32 会话 1、管理员 PowerShell 中检查命名管道，见 [pipe-access.txt](test-evidence/pipe-access.txt)：

```text
PIPES=ntvsd
PIPE_COUNT=1
CONNECT_ERROR=None ... System.UnauthorizedAccessException ...
CONNECT_ERROR=Asynchronous ... System.UnauthorizedAccessException ...
```

即 Win32 能看到 `\\.\pipe\ntvsd`，但 `NamedPipeClientStream.Connect` 返回“对路径的访问被拒绝”。这是 0.2.0 在默认安全描述符下的结果；0.3.0 已改为显式 DACL 并提供 `ntvsdctl.exe`，见第 0 节。`fork-verify.txt` 中的 `PIPE_ERROR` 只是同一连接失败的编码损坏记录，清晰的异常类型见 `pipe-access.txt`。

因此在 0.2.0 的最终 VM 在 Win32 阶段没有受支持的管理客户端：要执行 `exit` 需要自备 Native 客户端；没有客户端时只能在 Win32 强制结束 `ntvsd`（这会跳过 `ExecStop=`）。0.3.0 的 Win32 CLI 回归见第 0 节。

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
- **0.2.0 的 `ntvsd.exe exit` / `manager-exit` 最终 VM 端到端路径未完成复验**：Win32 连接被拒绝，临时客户端测试中也没有留下一次成功的 CLI exit 证据。0.3.0 已通过 `ntvsdctl.exe exit` 实测，见第 0 节。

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

## 9. 0.2.0 未覆盖或仅部分覆盖

- x86 只做了构建、PE 与导入验证，未在 x86 Native Windows 上运行。
- `init` 创建 `--resident` 子进程失败的路径没有在 VM 中诱导失败；代码会写日志/启动画面并返回 0。
- `default.target` 启动部分失败、子进程因锁冲突或初始加载失败而退出的路径没有做逐项 VM 压测；空载（目标不存在）与正常目标启动已覆盖。
- 0.2.0 的 `ntvsd.exe exit` / `manager-exit` 未通过 CLI 端到端复验；0.3.0 已通过 `ntvsdctl.exe exit` 复验并验证 `NTVSD_AFTER_EXIT=0`。运行中 supervisor 当时是通过强制停止来清理的。
- 0.2.0 构建上的 `stop`/`restart`、`ExecStop=`、`Restart=` 自动重启、停止传播、`ExecStop=` 超时、非 Native 拒绝等管理语义没有在新架构上逐项重跑。0.3.0 已复验 `stop`/`start` 与 9 个 target 的共享闭包停止传播（第 0.4 节）；`restart`、`ExecStop=`、`Restart=` 仍未重跑。
- 没有自动日志轮转、日志级别、错误输出捕获；写入失败和超大响应截断没有专项测试。
- 0.2.0 时 Win32 管理员连接命名管道被拒绝；0.3.0 已用显式 SYSTEM+Administrators DACL 和 `ntvsdctl.exe` 覆盖管理员访问，并用截图记录非管理员拒绝；没有测试远程 IPC 或其他自定义 ACL。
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
- 修改 `BootExecute` 前请创建 VM 快照或保留 WinRE 恢复手段。引导器现在不会等待服务或会话，但损坏的钩子二进制仍可能影响早期启动。0.3.0 起可在管理员 Win32 PowerShell 中使用 `C:\Windows\ntvsd\ntvsdctl.exe exit` 停止 supervisor；强制结束仍会跳过 `ExecStop=`。
