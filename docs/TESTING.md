# 测试记录

## 1. 环境

| 项目 | 值 |
| --- | --- |
| 宿主机 | Windows，Visual Studio 2022 Community MSVC，WDK 7.1.0（`C:\WinDDK\7600.16385.1`） |
| 虚拟机 | Windows 10 Pro x64 22H2（build 19045），4 vCPU / 4 GiB，NAT 网卡 |
| 启动阶段 Shell | NativeShell v0.14.1 x64（安装为 `C:\Windows\System32\native.exe`） |
| 测试前 BootExecute | `autocheck autochk *`、`C:\Windows\ntvsd\ntvsd.exe boot`、`native Hello World!` |
| 测试通道 | VMware VNC `127.0.0.1:5910` 截图/键入；管理员 PowerShell；VMware `vmrun` 快照与冷启动 |
| 测试服务 | `tests/svc_stub.c`，Native x64，向 `C:\Windows\ntvsd\testrun\trace.txt` 追加 START/EXIT 事件 |

init 测试前 VM 安装的是 0.1.0，并新建了快照 `ntvsd-init-test-start`。

## 2. 构建与离线检查

| 检查 | 结果 |
| --- | --- |
| `pwsh scripts\test-host.ps1` | `139 checks, 0 failures` |
| x64 构建 | `Subsystem=Native`、`Machine=0x8664`、仅导入 `ntdll.dll` |
| x86 构建 | `Subsystem=Native`、`Machine=0x014C`、仅导入 `ntdll.dll` |
| 最终 x64 `build\x64\ntvsd.exe` SHA-256 | `5655A4507865CBD43E217E1A9846752CF1C807C7C074CC59DD494EF90BC70C32` |
| 最终 x86 `build\x86\ntvsd.exe` SHA-256 | `25DB2A606AAFA62A717DC2BDD6B1B99D41A5EE3B522124E745073A537372A1C2` |
| `/W4` 编译 | 0 个新增 warning；仅有 `include/ntapi.h(45)` 既有的 `C4201`（5 次） |

测试过程中构建过多个同源码的 x64 二进制：带 `boot-mark` / `boot-hold` 测试服务的详细启动轨迹在 `0BFB6AA0152E53E8AE82179196BD6FE0EAE126FF94E615A43E3CFE64D91CEEA7` 上采集；安装/卸载脚本回归记录在 `09F2D1D6AF7A3BB1B6AB288985AF4493D14EFA3FD4A53EEED0126C6E734CD737` 的构建上（[init-installers.txt](test-evidence/init-installers.txt)）；最终发行包中的 x64 为 `5655A450...`，并重新完成了干净安装、冷启动、CLI、NativeShell 退出交接和最终 Win32 检查。最终构建也验证了从 `VERSION` 生成头文件的链路：NativeShell 中 `ntvsd.exe version` 输出 `ntvsd 0.2.0`，安装目录包含 `VERSION`（内容 `0.2.0`）。

MSVC 生成物包含 PE 时间戳和 PDB GUID，因此相同源码在后续本地或 CI 重新构建后 SHA-256 可能不同；发布资产以随包的 `SHA256SUMS.txt` 为准。上表记录的是本次最终打包、并在 VM 中复验的本地构建哈希。

## 3. 0.2.0 init VM 回归

### 3.1 安装准备

在 0.1.0 的 Win32 桌面中停止旧 ntvsd，使用当时的 0.2.0 开发构建（`0BFB6AA0...`）中的 `install.ps1 -RegisterBoot -SessionExec 'C:\Windows\System32\native.exe'` 安装。安装器生成的配置和测试夹具：

- `BootExecute` 从 `autocheck autochk *`、`C:\Windows\ntvsd\ntvsd.exe boot`、`native Hello World!` 变为 `autocheck autochk *`、`C:\Windows\ntvsd\ntvsd.exe init`；`native Hello World!` 被移入会话服务并由 init 管理；
- `units\default.target` 含 `Session=native-shell.service`；
- `units\native-shell.service` 是 `Type=simple`、`ExecStart=C:\Windows\System32\native.exe`；
- 另外放入 `tests/units/boot-mark.service`（oneshot，约 200 ms）和 `boot-hold.service`（simple，带 `ExecStop`、`Restart=on-failure`），并用 `default.target.wants` 标记启用。

安装前后记录：[init-prep.txt](test-evidence/init-prep.txt)（还包含 ntvsd.exe、svc_stub.exe 的 SHA-256）。

### 3.2 阻塞式启动与顺序

冷启动后启动画面（[init-boot.png](images/init-boot.png)）：

```text
Starting default.target.
Started boot-mark.service (oneshot completed).
Started boot-hold.service (pid 436).
Started default.target (target).
Starting Native session native-shell.service.
Native Shell v0.14.1 x64 (build Dec 29 2026 23:43:27)
\??\C:\Windows\System32>
```

- init 在 `smss.exe` 的 BootExecute 中阻塞运行；NativeShell 是 init 启动的 `native-shell.service`，不再由 `smss.exe` 单独运行。
- `default.target` 及其 oneshot 服务先于会话服务启动。
- 在 NativeShell 中，`ntvsd.exe ping` 输出 `pong`；`status native-shell.service` 显示 `State: active (running)`、`PID: 444`（`init-boot.png` 就是该会话）。
- 最终构建的干净安装复验见 3.5 节。

### 3.3 会话退出与显式 exit

两种路径都通过真实启动阶段执行：

| 路径 | 观察 | 证据 |
| --- | --- | --- |
| NativeShell 自带的 `exit` | shell 进程结束 → init 检测到会话不再 active → 停止 `default.target`、`boot-hold.service`（运行 `ExecStop`）→ init 返回 → Windows 进入 Win32 | [init-after-auto.txt](test-evidence/init-after-auto.txt)、[init-win32.png](images/init-win32.png) |
| `ntvsd.exe exit` | CLI 收到停止所有 unit 的响应后，init 退出 → Windows 进入 Win32 | [init-after-explicit.txt](test-evidence/init-after-explicit.txt) |

随后在 Win32 中以高完整性 PowerShell 检查并确认：

- `NTVSD_PROCESSES=0`，`TEST_OR_SESSION_PROCESSES=0`；
- 测试服务轨迹（自动交接的单次启动）：

```text
START boot-mark pid=420
EXIT boot-mark code=0
START boot-hold pid=432
START stop-boot-hold pid=452
EXIT stop-boot-hold code=0
```

- `WINSTA_SESSION=1`，`IS_WIN32=Microsoft Windows NT 10.0.19045.0`，说明 init 已经退出，`smss.exe` 已继续启动 Win32。
- `init-after-explicit.txt` 的轨迹包含两次启动（保存轨迹前没有清空），因此能看到两组 `boot-mark` / `boot-hold` 记录；这不是重复启动。

### 3.4 安全回退

把 `units\default.target` 临时重命名为 `default.target.off` 后冷启动。init 找不到目标，打印错误并立即返回，没有 NativeShell；系统仍正常到达 Win32，见 [init-fallback-win32.png](images/init-fallback-win32.png)。之后恢复目标并继续最终安装。

代码对缺少 `Session=`、会话服务缺失、`Session=` 指向非 `service` 或 `Type=simple` 的情况走同一个安全返回路径；只对删除 `default.target` 做了实际 VM 启动测试。

### 3.5 最终干净安装与最终构建复验

回归结束后用最终发行包执行（均在 VM 的 Windows PowerShell 5.1 中）：

1. `install.ps1 -RegisterBoot -SessionExec 'C:\Windows\System32\native.exe'`；
2. `uninstall.ps1 -RestoreBoot`：BootExecute 恢复为 `autocheck autochk * | native Hello World!`，验证原始列表备份/恢复可用；
3. `install.ps1 -RegisterBoot`（不带 `-SessionExec`，使用已有 `default.target` 的 `Session=`）：再次接管 BootExecute，最终为 `autocheck autochk * | C:\Windows\ntvsd\ntvsd.exe init`；
4. 删除 `boot-mark.service`、`boot-hold.service`、`default.target.off`、`default.target.wants`、`bin`、`testrun` 及临时脚本。

安装器回归的完整记录见 [init-installers.txt](test-evidence/init-installers.txt)（使用上述 `09F2D1D6...` 构建）。随后将最终发行包（x64 `5655A450...`）重新安装到已清理的 unit 目录上，只保留 `default.target` 与 `native-shell.service`。

清理后的安装状态（[init-final-state.txt](test-evidence/init-final-state.txt)）：

- `ntvsd.exe` SHA-256 为最终构建 `5655A450...`；
- `units\` 中只有 `default.target`、`native-shell.service`；
- `default.target` 含 `Session=native-shell.service`，且没有测试服务 marker；
- `TESTRUN_EXISTS=False`、`STUB_EXISTS=False`、`NTVSD_PROCESSES=0`（当时处于 Win32）。

冷启动最终安装后（[init-final-boot.png](images/init-final-boot.png)）：

```text
Starting default.target.
Started default.target (target).
Starting Native session native-shell.service.
Native Shell v0.14.1 x64 (build Dec 29 2026 23:43:27)
\??\C:\Windows\System32>
```

在 NativeShell 中运行 `ntvsd.exe version` 输出 `ntvsd 0.2.0`，`ping` 返回 `pong`，`status` 显示：

```text
ntvsd init: running
units loaded: 2
native session: native-shell.service (active)
```

并列出 `default.target`（active）与 `native-shell.service`（active (running)，PID 424），见 [init-final-status.png](images/init-final-status.png)。随后在 NativeShell 中 `exit`，系统进入 Win32（[init-win32.png](images/init-win32.png)）。Win32 侧最终检查（[init-final-after-boot.txt](test-evidence/init-final-after-boot.txt)）：

```text
BOOT_EXECUTE=autocheck autochk * | C:\Windows\ntvsd\ntvsd.exe init
NTVSD_SHA256=5655A4507865CBD43E217E1A9846752CF1C807C7C074CC59DD494EF90BC70C32
INSTALLED_VERSION=0.2.0
NTVSD_OR_SESSION_PROCESSES=0
UNITS=default.target,native-shell.service
TESTRUN_EXISTS=False
STUB_EXISTS=False
WIN32_SESSION=1
```

最终验证后，仅把最终发行包中的 `docs\`、`README.md`、`LICENSE`、`VERSION`、`examples\` 同步到 `C:\Windows\ntvsd\`；`ntvsd.exe`、`units\` 与 `BootExecute` 未再改变。

### 3.6 安装器/卸载器观察

- 0.2.0 安装器在 VM 的 Windows PowerShell 5.1 中实际运行；`-SessionExec` 生成 unit、`-RegisterBoot` 接管 BootExecute，均产生预期输出；
- 省略 `-SessionExec` 的 `install.ps1 -RegisterBoot` 在已有有效 `default.target` / `Session=` 时成功；
- `uninstall.ps1 -RestoreBoot` 恢复了备份中的 `native Hello World!` 启动项；
- `uninstall.ps1 -Purge` 未在最终 VM 上执行（避免删除最终验证过的安装）；其逻辑为检查 ntvsd 进程后删除固定安装目录。

## 4. 0.1.0 单元语义历史回归

init 化之前，0.1.0 的 supervisor 模式在同一个 VM 上完成了 19 项回归（旧截图和轨迹仍保存在 `docs/images` 与 `docs/test-evidence`）。这些测试覆盖 manager 的单元事务语义；0.2.0 复用同一套 manager 代码，本次只重跑了与 init 生命周期直接相关的子集（target 闭包、oneshot、simple + `ExecStop`、会话监督、交接和 CLI 状态），没有重跑全部 19 项。旧矩阵中的按需拉起、`boot` 命令和 supervisor 退出行为已被 0.2.0 的 init 生命周期取代。

| 旧测试 | 结果 | 历史证据 |
| --- | --- | --- |
| 依赖排序 + oneshot + target | 通过 | [order-start.txt](test-evidence/order-start.txt)、[order-target.png](images/order-target.png) |
| target 启停与共享服务 | 通过 | [group-stop.txt](test-evidence/group-stop.txt)、[target-stop-shared.png](images/target-stop-shared.png) |
| 硬依赖停止传播 | 通过 | [requires-stop.txt](test-evidence/requires-stop.txt)、[requires-stop-propagation.png](images/requires-stop-propagation.png) |
| 服务 restart | 通过 | [restart.txt](test-evidence/restart.txt)、[service-restart.png](images/service-restart.png) |
| simple 干净退出 | 通过 | [service-trace.txt](test-evidence/service-trace.txt)、[clean-exit.png](images/clean-exit.png) |
| 自动重启（on-failure） | 通过 | [service-trace.txt](test-evidence/service-trace.txt)、[auto-restart.png](images/auto-restart.png) |
| oneshot RemainAfterExit + ExecStop | 通过 | 同旧 `service-trace` 夹具 |
| ExecStop 超时 | 通过 | 同旧矩阵说明 |
| Conflicts | 通过 | — |
| Requires 失败阻断 / 缺失 Requires / Wants 失败 | 通过 | — |
| 非 Native 拒绝 | 通过 | — |
| 排序环 | 通过 | — |
| enable / is-enabled / disable | 通过 | [enable-disable-boot.png](images/enable-disable-boot.png) |
| BootExecute 钩子（0.1.0 的 `boot` 客户端） | 历史通过，0.2.0 已改为阻塞式 init | [boot-hook.png](images/boot-hook.png) |
| supervisor exit 与懒拉起 | 历史通过，0.2.0 已移除懒拉起 | — |

旧的最终干净安装记录（[final-state.txt](test-evidence/final-state.txt)、`final-clean-boot.png`、`final-smoke.png`）对应 0.1.0，仅作为历史证据保留，不代表当前安装状态。

## 5. 未覆盖或仅部分覆盖

- x86 仅做构建、PE 和导入验证；未在 x86 Native Windows 上运行。
- 完整的 0.1.0 19 项单元事务矩阵没有在 0.2.0 全部重跑；本次重点验证 init 生命周期。
- `Restart=always` 下会话服务持续重启、因此 Native 阶段不结束的路径未在 VM 中单独实测。
- `default.target` 存在但缺少 `Session=`、会话服务缺失或会话为 `Type=oneshot` 的安全回退没有逐个做 VM 启动测试；只做了删除 `default.target` 的回退测试。
- 会话服务启动失败、target 部分失败后仍进入 NativeShell 的分支未单独做 VM 测试。
- `stop native-shell.service`（而不是 NativeShell 自带 `exit` 或 CLI `exit`）触发交接的路径未单独测试。
- 多个并发客户端、管道恶意输入/ACL、服务派生子进程清理、高负载/长时间稳定性未做压力测试。
- 运行期间修改 unit 文件、删除活动 unit 后的 `runtime-only` 生命周期未在 VM 中单独验证。
- `uninstall.ps1 -Purge` 未执行。
- 一次 `Restart-Computer -Force` 在 VMware EFI 固件阶段报 `The firmware encountered an unexpected exception`，与 ntvsd 无关；之后改用 `Stop-Computer -Force` 后 `vmrun start` 冷启动完成全部 VM 验证。

## 6. 复现提示

- 宿主机：`pwsh scripts\test-host.ps1`、`pwsh scripts\build.ps1 -Architecture all`、`pwsh scripts\package.ps1 -SkipBuild`。
- VM：安装器与卸载器需要管理员 PowerShell；Native init 阶段只能用 VNC/物理键盘与 NativeShell 交互。
- 会话与测试夹具：`tests/units/default.target`、`tests/units/native-shell.service`、`tests/units/boot-mark.service`、`tests/units/boot-hold.service`。
- 测试夹具依赖 `C:\Windows\ntvsd\bin\svc_stub.exe` 与 `C:\Windows\ntvsd\testrun\`（由临时测试脚本准备，不在发行包中）。
- 修改 `BootExecute` 前请创建快照；错误条目或永不结束的会话可能让 VM 停在 Native 阶段。恢复方法：VM 快照，或在 WinRE 中修改离线 `SYSTEM` hive 的 `Session Manager\BootExecute`。
