# 测试记录

## 1. 环境

| 项目 | 值 |
| --- | --- |
| 宿主机 | Windows，Visual Studio 2022 Community MSVC，WDK 7.1.0（`C:\WinDDK\7600.16385.1`） |
| 虚拟机 | Windows 10 Pro x64 22H2（build 19045），4 vCPU / 4 GiB，NAT 网卡 |
| 启动阶段 Shell | NativeShell v0.14.1 x64（作为 `native.exe` 安装在 `C:\Windows\System32`） |
| 原始 BootExecute | `autocheck autochk *`，`native Hello World!` |
| 测试通道 | VMware VNC `127.0.0.1:5910` 截图/键入；管理员 PowerShell；VMware `vmrun` 快照 |
| 测试服务 | `tests/svc_stub.c`，Native x64，向 `C:\Windows\ntvsd\testrun\trace.txt` 追加 START/EXIT 事件 |

VM 快照：原有 `快照 1`，以及测试前新建的 `ntvsd-installed-before-boot`（安装测试文件、尚未修改 BootExecute 时）。

## 2. 构建与离线检查

| 检查 | 结果 |
| --- | --- |
| `pwsh scripts\test-host.ps1` | `118 checks, 0 failures` |
| x64 构建 | `Subsystem=Native`、`Machine=0x8664`、仅导入 `ntdll.dll` |
| x86 构建 | `Subsystem=Native`、`Machine=0x014C`、仅导入 `ntdll.dll` |
| 最终 x64 `build\x64\ntvsd.exe` SHA-256 | `CD2D8F23347EF8C549278B8F64A75BA54A679B657234F68DF7C42CF2C321CC9B` |
| 最终 x86 `build\x86\ntvsd.exe` SHA-256 | `D01D7CEFD60ED9C0053AADF1773FE6F3CDBEA96F6C0BD11BA9970ED70FC3F163` |

详细 VM 回归使用的 x64 构建是 `4B7538A16DAF65968C5A54977799217C666052B12D6AB2F199308329F8DAAD9A`。之后的源码差异仅是 `main.c` 帮助文字中 `enable/disable/is-enabled` 的参数记号从 `UNIT...` 修正为 `UNIT`；行为逻辑没有变化。最终构建 `CD2D8F...` 用于干净安装后的最终启动冒烟。

## 3. 最终 VM 回归矩阵

以下均在 NativeShell 的启动画面中，通过真实 Native `ntvsd.exe` 执行。命令输出同时用 `--output C:\t\...` 收集（避开 NativeShell 的 127 字符行限制）。

| # | 测试 | 执行与观察 | 结果 |
| --- | --- | --- | --- |
| 1 | 原生加载与自动拉起 supervisor | `ntvsd.exe ping`：首次自动启动 daemon；响应 `pong` | 通过 |
| 2 | BootExecute 启动钩子 | 安装时 BootExecute 从 `autocheck autochk *`、`native Hello World!` 两项，变为 `autocheck autochk *`、`C:\Windows\ntvsd\ntvsd.exe boot`、`native Hello World!` 三项；重启后启动画面显示 `Booting default.target.` / `Started default.target (target).`，随后出现 NativeShell；`is-active default.target` 输出 `active` | 通过（见 [boot-hook.png](images/boot-hook.png)） |
| 3 | 依赖排序 + oneshot + target | `start order.target`：输出 `Started order-b.service (oneshot completed).`、`Started order-a.service (oneshot completed).`、`Started order.target (target).`；服务轨迹中 `order-b` EXIT 在 `order-a` START 之前 | 通过（[order-start.txt](test-evidence/order-start.txt)、[order-target.png](images/order-target.png)） |
| 4 | target 启停与共享服务 | 启动 `group-one.target`、`group-two.target`；停止 `group-one.target` 后：`group-one.target`、`svc-two.service`、`svc-one.service` 已停止；`svc-shared.service` 与 `group-two.target` 仍 active | 通过（[group-stop.txt](test-evidence/group-stop.txt)、[target-stop-shared.png](images/target-stop-shared.png)） |
| 5 | 硬依赖停止传播 | 在 `svc-shared.service` 活动时启动 `req-shared.service`（`Requires=svc-shared`）；停止 `svc-shared.service` 先停 `req-shared.service`，再停 `svc-shared.service`；只 `Wants=` 的 `group-two.target` 仍 active | 通过（[requires-stop.txt](test-evidence/requires-stop.txt)、[requires-stop-propagation.png](images/requires-stop-propagation.png)） |
| 6 | 服务 restart | `svc-shared.service` PID 612 → `restart` 输出 `Stopped` 后 `Started svc-shared.service (pid 628).`；`group-two.target` 保持 active | 通过（[restart.txt](test-evidence/restart.txt)、[service-restart.png](images/service-restart.png)） |
| 7 | simple 干净退出 | `start clean-exit.service` 后进程退出码 0；稍后 `is-active` 为 `inactive`，轨迹记录 `EXIT clean-exit code=0` | 通过（[service-trace.txt](test-evidence/service-trace.txt)、[clean-exit.png](images/clean-exit.png)） |
| 8 | 自动重启 | `restart-test.service` 每 150 ms 以状态 3 退出，`Restart=on-failure`、`RestartSec=200ms`；`status` 显示 `State: activating (auto-restart)`、`RestartPending: yes`、`Error: main process exited with status 3`；轨迹出现大量新 PID 的 START/EXIT；`stop` 后取消并 inactive | 通过（[service-trace.txt](test-evidence/service-trace.txt)、[auto-restart.png](images/auto-restart.png)） |
| 9 | oneshot RemainAfterExit | `start oneshot-remain.service` 输出 `oneshot, remains active`，`is-active` 为 active；`stop` 运行 `ExecStop=`（轨迹有 `START stop-remain` / `EXIT stop-remain code=0`）后为 inactive | 通过 |
| 10 | ExecStop 超时 | `stop-slow.service` 的 `ExecStop` 为 1000 ms，`TimeoutStopSec=300ms`；停止时输出 `Warning: ExecStop for stop-slow.service timed out; terminating it.` 然后成功停止 | 通过 |
| 11 | Conflicts | 启动 `conflict-a.service`，再启动 `conflict-b.service`（冲突）：自动停止 `conflict-a.service`，启动 `conflict-b.service`；`is-active` 为 inactive / active | 通过 |
| 12 | 必需依赖失败阻断 | `req-main.service` 的 `Requires=broken.service`；`broken` oneshot 以状态 7 退出：输出 `Failed to start broken.service: oneshot exited with status 7` 和 `Failed to start req-main.service: a required dependency failed to start`；`req-main` 未创建进程 | 通过 |
| 13 | 缺失 Requires | `start bad-requires.service`：`Failed to start bad-requires.service: required unit missing.service was not found.` | 通过 |
| 14 | 弱依赖失败 | `start wants-target.target`：`broken.service` 失败，target 仍 `active`；命令因闭包中有失败 job 返回 1（输出逐项记录） | 通过 |
| 15 | 非 Native 拒绝 | `win32.service` 指向 `C:\Windows\System32\cmd.exe`：启动失败 `is not a Native (Subsystem=1) image`，未创建进程 | 通过 |
| 16 | 排序环 | `start cycle-a.service cycle-b.service`（`After` 互相指向）：`Start transaction failed: dependency/ordering cycle involving cycle-a.service` | 通过 |
| 17 | enable / is-enabled / disable | `auto.service` 初始 `disabled`；`enable auto.service` 创建 `default.target.wants\auto.service`；`is-enabled` 为 `enabled`；`disable` 移除标记并输出 `disabled` | 通过（[enable-disable-boot.png](images/enable-disable-boot.png)） |
| 18 | boot 和默认目标 | enable 后 `boot`：输出 `Booting default.target.`、`Started auto.service (pid 692).`，`is-active default.target auto.service` 两者 active；`stop default.target` 同时停 auto 和 target | 通过 |
| 19 | supervisor exit 与懒启动 | `ntvsd.exe exit` 停止所有活动/失败/待重启 unit，打印 `ntvsd supervisor exiting.`；之后 `ping` 自动拉起新 supervisor 并返回 `pong` | 通过 |

服务轨迹（[service-trace.txt](test-evidence/service-trace.txt)）还确认了 `svc-one` / `svc-two` 的 `ExecStop` 分别在 target 停止时运行，而 `svc-shared` 未被停止时没有执行停止命令。

## 4. 启动期间发现并修复的问题

这些问题都是通过真实 NativeShell/BootExecute 测试暴露出来并回归验证的：

1. **PE `Subsystem` 按 4 字节读取**：`ntvsd` 自身被误判为非 Native。改为 `USHORT` 读取（offset 仍为可选头 + 68）。
2. **`NtCreateNamedPipeFile` 返回 `STATUS_INVALID_PARAMETER`**：默认超时传入 `0` 相对时间无效；改为相对负时间（`-50000 * 10000`）。
3. **客户端连接超时**：服务端异步 `NtReadFile` 在没有客户端时返回 `STATUS_PIPE_LISTENING (0xC00000B3)`，原实现误当作管道故障并重建实例。改为保留同一管道并在监听态轮询/重试。
4. **unit 列表为 0**：`NtQueryDirectoryFile` 能读到 25 个条目，但早期 BootExecute 环境中 `RtlUnicodeStringToAnsiString` 对所有文件名都失败。由于 unit 名称限定 ASCII，改为直接 UTF-16→ASCII 复制，并采用重叠目录查询 + 事件等待。
5. **target 停止语义写反**：软停止成员“仍被外部活动 unit 需要”时本应保留，原条件把不需要的保留、需要的停掉。修正后 `group-one.target` 停止只停专属服务，`svc-shared.service` 保留。
6. **测试夹具问题**：`order-a`/`order-b` 最初缺少 `--exit-after`，导致 oneshot 按 30 秒超时（实际验证了超时路径）；补充后排序测试通过。
7. **NativeShell 行限制（测试环境限制，非 ntvsd 缺陷）**：NativeShell v0.14.1 的输入位置 `CHAR CurrentPosition` 在超过 127 字符时溢出，长命令会被截断。测试中改用 `C:\t\...` 短输出路径，并在文档中提示。

## 5. 最终干净安装与启动冒烟

详细回归后，删除 VM 中的测试夹具与测试服务，使用发布包执行 `install.ps1 -RegisterBoot` 做一次干净安装（安装结果见本节末尾的记录）：

- `C:\Windows\ntvsd\ntvsd.exe` 为最终构建 `CD2D8F23347EF8C549278B8F64A75BA54A679B657234F68DF7C42CF2C321CC9B`；
- `C:\Windows\ntvsd\units\` 为空（测试单元只在仓库的 `tests/units/`）；
- 安装文档、示例以及 `install.ps1` / `uninstall.ps1` 的来源包不留在活动 unit 目录；
- `BootExecute` 为：
  `autocheck autochk *`、`C:\Windows\ntvsd\ntvsd.exe boot`、`native Hello World!`；
- 最终重启进入 NativeShell，启动画面打印 `ntvsd supervisor started; no default.target is installed.`，随后出现 NativeShell 提示符；在该会话中 `ntvsd.exe ping` 返回 `pong`，`list-units` 显示 `(no units loaded)`。

最终验证证据：

- 干净启动画面：[final-clean-boot.png](images/final-clean-boot.png)
- ping 与空 unit 列表：[final-smoke.png](images/final-smoke.png)
- 安装后从高完整性 PowerShell 回传的磁盘/注册表检查：[final-state.txt](test-evidence/final-state.txt)，其中确认了最终 `BootExecute`、`ntvsd.exe` SHA-256 为 `CD2D8F...`、安装文件 24 个、`active_unit_files=0`、`testrun_exists=False`、`svc_stub_exists=False`、`ntvsd` 进程存活 1 个。

随后只把包含最终测试证据的新版文档从最终发行包同步到 `C:\Windows\ntvsd\docs`（并更新安装目录中的 README/LICENSE）；`ntvsd.exe`、`units\` 和 `BootExecute` 未再改变。

## 6. 未覆盖或仅部分覆盖

- x86 仅做构建、PE 和导入验证；未在 x86 Native Windows 上运行。
- `Restart=always` 下“正常退出也重启”的路径由代码审查覆盖；VM 中主要跑的是 `on-failure`（`restart-test`）和干净退出（`clean-exit`）。
- `Before=` 显式反向排序、同一事务内两个 `Conflicts` 成员的启动前拒绝：解析/事务代码存在并有宿主解析测试，VM 未单独构造夹具。
- `TimeoutStartSec=0` 无限等待、`TimeoutStopSec=0` 无限等待未单独测试。
- 多个并发客户端、管道恶意输入/ACL、服务派生子进程清理、高负载/长时间稳定性未做压力测试。
- 运行期间修改 unit 文件并观察 `runtime-only` 条目的完整生命周期只在实现层设计，VM 未单独验证删除活动 unit 文件的场景。
- `uninstall.ps1` 未在最终 VM 上实际执行（避免移除最终验证过的安装）；其逻辑仅为移除 BootExecute 钩子、可选删除固定安装目录。

## 7. 复现提示

- 宿主机：`pwsh scripts\test-host.ps1`、`pwsh scripts\build.ps1`。
- VM：需要管理员 PowerShell 安装；NativeShell 启动阶段只能用 VNC/物理键盘交互。
- 测试夹具依赖 `C:\Windows\ntvsd\bin\svc_stub.exe` 与 `C:\Windows\ntvsd\testrun\`（由临时安装/测试脚本准备，不在发行包中）。
- 修改 `BootExecute` 前请创建快照；错误条目可能让 VM 卡在 `smss.exe` 阶段。恢复方法：VM 快照，或在 WinRE 中修改离线 `SYSTEM` hive 的 `Session Manager\BootExecute`。
