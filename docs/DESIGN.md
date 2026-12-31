# ntvsd 设计

## 1. 目标与边界

ntvsd 是一个运行在 Windows Native Mode 的服务管理器：PE `Subsystem=Native (1)`，由 `smss.exe` 的 `BootExecute`、NativeShell 或其他 Native 进程启动，只导入 `ntdll.dll`。它只启动 Native 程序，不把 Win32 程序作为服务执行。

为了保持范围小而明确，只建模两种 unit：

- **service**：一个由 supervisor 创建并监督的 Native 主进程（simple），或一次等待完成的 Native 任务（oneshot）。
- **target**：由依赖闭包构成的分组/同步点，没有自己的进程。

不包含 systemd 的 timer、journal/统一日志、socket activation、mount、path、slice、cgroup、automount、用户 unit、D-Bus、template unit 等。

## 2. 总体结构

```text
BootExecute 或 NativeShell
        │  运行 ntvsd.exe <command> / ntvsd.exe boot
        ▼
  ntvsd.exe (客户端角色)
        │  连接 \Device\NamedPipe\ntvsd，必要时先按需启动
        │  RtlCreateUserProcess("...\ntvsd.exe --daemon")
        ▼
  ntvsd.exe --daemon（常驻 supervisor，Native）
        │  单线程事件循环：管道 I/O + 服务进程句柄轮询
        ├─ 加载 C:\Windows\ntvsd\units\*.service/*.target
        ├─ 合并 target.wants / target.requires 标记
        ├─ start/stop/restart 事务与依赖排序
        ├─ RtlCreateUserProcess 启动 Native 服务
        └─ NtWaitForSingleObject 监督退出、执行 Restart 策略
```

源码分层：

| 文件 | 职责 |
| --- | --- |
| `src/main.c` | 客户端命令行、帮助、输出选项、按需拉起 supervisor |
| `src/daemon.c` | 单实例锁、异步命名管道服务端、命令分发、事件循环 |
| `src/manager.c` | 启动/停止/重启事务、拓扑排序、进程监督、自动重启、状态格式化 |
| `src/unit_store.c` | 扫描 unit 目录、解析、启用标记、重载、runtime-only 保留、enable/disable |
| `src/unit_parse.c` | 纯 C、可宿主测试的 `key=value` 解析器与时间解析 |
| `src/ntio.c` | NT 文件/目录 I/O、PE 校验、进程创建/等待/终止、管道客户端、输出 |
| `include/ntapi.h` | 为避免依赖完整 NDK/phnt 而手写的最小 NT API 声明与结构定义 |
| `include/ntvsd_unit.h` | 不依赖 Windows 头的 unit 配置模型 |
| `include/ntvsd.h` | 运行时结构、常量、跨模块接口 |

## 3. 构建与产物约束

- 使用 VS 2022+ 的 MSVC 编译器，`/TC` 按 C 编译；头文件和库来自 WDK 7.1.0（`inc/ddk`、`inc/api`、`inc/crt`、`lib/win7/...`）。
- 链接参数：`/SUBSYSTEM:NATIVE /NODEFAULTLIB /ENTRY:NtProcessStartup`（x86 为 `NtProcessStartup@4`），库为 `nt.lib`、`ntdll.lib`、`ntdllp.lib`、`BufferOverflow.lib`。
- 构建脚本在链接后验证 PE header 的 Subsystem 为 1，并检查 `dumpbin /imports` 的唯一 DLL 为 `ntdll.dll`。
- 不链接 CRT、kernel32、user32、advapi32 等。使用 ntdll 导出的老式 C 运行时（`_snprintf`、`_vsnprintf`、`strlen` 等）与手写字符串/输出辅助。

## 4. Unit 加载与重载

`ntvsd_units_reload()` 在每次处理远程命令前调用：

1. 把当前 unit 表和运行时字段保存到静态备份。
2. 清空内存表，枚举 `C:\Windows\ntvsd\units`：
   - 只处理合法 `.service` / `.target` 文件名；
   - 读取完整文件（要求小于 16 KiB），解析到配置结构；失败时保留 unit 并记录 `load_error`；
   - 对 target 扫描 `<target>.wants`、`<target>.requires`，把文件名作为 `Wants=` / `Requires=` 追加到配置。
3. 把旧运行时字段按名称合并回新配置。
4. 如果某个仍活动的 unit 文件已被删除，将它连同旧配置与运行时状态一起保留为 **runtime-only** 条目，使其仍可停止，直到退出或停止后下次重载消失。
5. 按名称排序，返回加载数量。

若重载失败（目录无法打开、unit 数量超过 128 等），恢复上一份表并报错；不会丢弃当前活动状态。

文件枚举使用 `NtQueryDirectoryFile` 搭配事件完成。**早期启动阶段 NLS/ANSI 转换不可靠**，因此目录项文件名由 UTF-16 手动转 ASCII；非 ASCII 文件名被跳过。这一实现选择也解释了限制中的 ASCII 约定。

## 5. 启动事务

### 5.1 闭包

从请求的 unit 出发做 BFS：

- `Requires=`：找不到目标 unit → 整个事务在启动任何进程前失败。
- `Wants=`：找不到 → 打印警告并跳过。
- 已加载但 `load_error` 的 unit 仍进入闭包；它的 job 会直接失败。
- 不为失败分支做“预回滚”。

### 5.2 图与拓扑序

为闭包中的 unit 构造有向图：

- 已解析的 `Requires=` / `Wants=` 依赖：依赖 → 依赖者。
- `After=X`：X → 本 unit。
- `Before=X`：本 unit → X。
- 仅当两端都在闭包中才加边；重复边只计一次。

Kahn 拓扑排序选择下标最小的零入度节点（unit 表已按名称排序，确定性）。存在未放置节点时报环，事务在改变状态前中止。

### 5.3 冲突

- 闭包内部任意两 unit 通过任一侧 `Conflicts=` 相互冲突 → 事务在改变状态前失败。
- 对闭包外仍活动（active、运行中或待重启）的冲突 unit，先调用带硬传播的停止事务。停止失败则整个启动事务中止。

### 5.4 Job 执行

按拓扑序串行执行：

1. 若 unit 已是 `active`：跳过（但闭包中未活动的依赖仍各自有 job）。
2. 配置加载错误：置 `failed`，记错误。
3. 任一 `Requires=` 依赖的 job 失败：置 `failed` 为 “a required dependency failed to start”，不创建进程。
4. target：置 `active`，记录启动时间。
5. service：启动主进程（simple 立即成功；oneshot 等待退出）。
   - simple 成功：`active (running)`、保存进程句柄/PID。
   - oneshot 成功且 `RemainAfterExit=no`：`inactive`；否则 `active (exited)`。
   - 失败：`failed`、错误说明。
6. 任意 job 失败都会使整条命令最终返回 1；此前已启动的 unit 不回滚。弱依赖失败不会阻止 `Wants=` 的所有者变为 active。

## 6. 停止事务

停止事务用四类掩码：

- `mask`：要停止的 unit 集合。
- `hard`：显式请求的 unit，以及因 `Requires=` 被硬传播到的依赖者；它们不会因“仍被需要”而取消。
- `soft`：作为停止 target 的 `Requires=` / `Wants=` 闭包被拉入的 unit。
- 未标记的成员是显式请求的 target 自身（不是软停止），或者普通显式 service。

算法：

1. 初始 `mask` = 请求的 unit；普通 stop 时 `hard` = 请求的 unit，restart 使用 `propagate_dependents=0` 从而不硬传播。
2. 硬传播（普通 stop）：循环扫描活动/运行中/待重启且有 `Requires=` 指向 `hard` 成员的 unit，将其加入 `mask` 并标记 `hard`，重复到不动点。
3. target 闭包：把所有在 `mask` 中的 target 的 `Requires=` / `Wants=` 依赖入队；对需要停止（非 inactive、有进程或待重启）且尚未在 `mask` 的成员加入并标记 `soft`；若加入的是 target，继续展开它的依赖。
4. 共享保护：反复扫描 `soft` 且非 `hard` 的成员；如果存在 `mask` 外的活动/运行中/待重启 unit，其 `Requires=` 或 `Wants=` 引用该成员，则把该成员从 `mask` 中移除。反复到不动点。移除一个被保留的 target 后，下一轮它成为“外部活动 unit”，从而继续保留它自己的依赖。
5. 用第 5 节的图（只看 `mask` 内节点）做拓扑排序，再逆序执行。
6. target：直接清理为 inactive 并打印；service：执行下一节的停止流程。

停止不自动启动、不自动重试。

## 7. 服务停止与监督

### 停止

- simple 主进程若已退出：不执行 `ExecStop=`，只清理句柄。
- 主进程仍活着，或 oneshot `RemainAfterExit=yes` 为 active：
  - 若配置 `ExecStop=`，以相同工作目录启动并等待至 `TimeoutStopSec=`（0 为无限）；超时则终止该停止命令并打印警告；非零退出打印警告。
  - 随后若主进程仍在，使用 `NtTerminateProcess` 终止并等待其结束。
- 终止主进程失败时保持 `failed` 并返回 1；成功时置 `inactive`、清 PID/错误/退出码。
- Native 进程没有标准信号；`ExecStop=` 不能替代终止，ntvsd 始终在最后终止残留主进程。

### 轮询与自动重启

supervisor 是单线程的。当没有命令正在处理时，它用 `NtWaitForSingleObject` 在管道事件上等待约 100 ms；超时即调用 `ntvsd_supervisor_tick()`，并在每次请求处理后再次调用。

tick 做两件事：

1. 对状态为 active 且持有句柄的 simple 服务用零超时 `NtWaitForSingleObject` 检查进程是否退出，读取退出码并关闭句柄。
   - 退出码 0：`always` → 计划重启；否则 `inactive`。
   - 非零：`failed`；`on-failure` / `always` → 计划重启。
2. 对到期且未取消的待重启 simple 服务再次执行启动。exec 再次失败时仍保持 `activating (auto-restart)` 并按 `RestartSec=` 重试。

限制：如果 supervisor 正在执行一个长时间的同步命令（例如等待一个很慢的 oneshot，或等待一个超时的 `ExecStop=`），其他服务的退出检测/自动重启会被推迟到该命令结束。单线程模型没有额外监督线程。

## 8. 进程创建与验证

`ntvsd_spawn()`：

1. 从 Exec 行解析可执行路径（支持引号路径）；检查绝对盘符路径。
2. `ntvsd_validate_native_image()` 读取 PE 前 8 KiB，检查：
   - `MZ`、有效 PE 签名、PE32/PE32+ 可选头；
   - `Subsystem == 1`；
   - `Machine` 与当前构建架构一致（x64: `0x8664`，x86: `0x014C`）；
   - 不是 DLL（Characteristics 不包含 `IMAGE_FILE_DLL`）。
3. 把路径、命令行、DLL 目录（`C:\Windows\System32`）、工作目录转换为 Unicode；使用空环境块，调用 `RtlCreateProcessParameters`。
4. `RtlDosPathNameToNtPathName_U` 生成 NT 映像路径，`RtlCreateUserProcess` 创建挂起进程。
5. 再次检查返回的 `SECTION_IMAGE_INFORMATION.SubSystemType == 1`；`NtResumeThread` 启动线程，关闭线程句柄，保留进程句柄与 PID。
6. 释放 Unicode 字符串与进程参数。

它没有 `CreateProcess` 的 Win32 句柄继承/控制台/stdio 语义；服务的 I/O 只能靠 Native API 自己完成。

## 9. Supervisor 与 IPC

### 进程

- `--daemon` 初始化静态 supervisor 表，创建 `run`/`units` 目录。
- 独占打开 `C:\Windows\ntvsd\run\ntvsd.lock`，共享模式为 0；如果已被占用则打印 `a supervisor is already running.` 并退出。
- 初次加载 unit 失败会打印原因，关闭锁并退出。
- supervisor 自身不写日志；只在致命启动错误时使用 `NtDisplayString`。

### 管道

- 用 `NtCreateNamedPipeFile` 创建 `\Device\NamedPipe\ntvsd` 的服务端；若返回失败，再尝试 `\??\pipe\ntvsd`（兼容不同路径解析环境）。
- 管道是字节流，最大 4 个实例，输入/输出配额 4 KiB / 64 KiB，默认超时 50 秒（相对负值）。
- 服务端用重叠 `NtReadFile` + 通知事件等待客户端。重要细节：无客户端时异步读不挂起而是返回 `STATUS_PIPE_LISTENING (0xC00000B3)`；服务端保持同一个管道句柄，短暂轮询并 tick，不重建实例。
- 帧为 4 字节小端长度 + 正文。请求长度上限 `NTVSD_REQUEST_MAX=2048`；响应最多约 64 KiB。
- 单线程一次处理一个请求；处理完成后关闭该实例并创建下一个监听实例。客户端在打开失败时重试。
- 出错/客户端断开后关闭实例并重建监听；不会因为单个坏请求退出。

### 客户端

- 先尝试 `NtOpenFile(\Device\NamedPipe\ntvsd, GENERIC_READ|GENERIC_WRITE|SYNCHRONIZE, FILE_SYNCHRONOUS_IO_NONALERT)` 约 0.5 秒，避免对正忙的 supervisor 重复拉起。
- 失败则用 `ntvsd_spawn("\"C:\\Windows\\ntvsd\\ntvsd.exe\" --daemon", ...)` 启动 supervisor，关闭本地进程句柄（子进程继续存活），再重试最多 10 秒。
- 同步发送、同步接收；解析响应首行退出码并返回之。
- `ensure_supervisor` 在 10 秒后仍失败时报告超时，返回 3。

## 10. 启动阶段集成

`smss.exe` 按顺序阻塞执行 `BootExecute` 的每个条目。NativeShell 是交互式的，所以 ntvsd 的钩子必须放在它前面：

```text
BootExecute (REG_MULTI_SZ):
  autocheck autochk *
  C:\Windows\ntvsd\ntvsd.exe boot
  native Hello World!
```

流程：

1. `smss.exe` 运行 `ntvsd.exe boot`。
2. 客户端发现无管道，启动 `ntvsd.exe --daemon`，等待管道就绪。
3. 客户端发送 `BOOT`，daemon 自动加载、若存在 `default.target` 则启动其闭包（包括已 enable 的 unit）。
4. 客户端收到响应并退出；daemon 作为孤儿/后台进程继续运行。
5. `smss.exe` 继续运行 NativeShell；用户可在 NativeShell 中调用 CLI 控制同一个 daemon（`status`、`start`、`stop`、`exit` 等）。
6. 退出 NativeShell 后 Windows 继续启动 Win32 子系统，daemon 仍留在系统中，直到 `exit` 或被终止。

`default.target` 不存在时 `boot` 仍返回 0，只启动空闲 supervisor 并输出提示。

## 11. 与 systemd 的有意差异

| 项目 | systemd | ntvsd |
| --- | --- | --- |
| 单元类型 | 多种 | 仅 service、target |
| 日志 | journal | 无，CLI 响应打印到启动画面；可选 `--output` 写入调用者文件 |
| 依赖 vs 排序 | 正交 | `Requires=` / `Wants=` 默认带“依赖先启动”的边，`Before=` / `After=` 补充 |
| 并发 | 并行 job | 单线程串行 |
| 启动事务失败 | 可能部分启动 | 同样不回滚；缺失必需依赖是启动前错误；弱依赖失败仍使命令返回 1 |
| 停止传播 | 复杂 | 硬 `Requires=` 传播 + target 闭包软停止/共享保留 |
| restart | 依赖关系中的 job 图 | service 只重启本身；target 重停闭包 |
| enable | 符号链接 | 空标记文件 |
| 常驻进程 | PID 1（或 user manager） | 普通 Native 进程，通过 BootExecute 的 `boot` 钩子启动 |
| 客户端拉起 | systemd 已常驻 | 客户端在管道缺失时按需拉起 supervisor |
| 配置重载 | 显式 daemon-reload | 每条远程命令前自动重新扫描 |

## 12. 安全与可靠性边界

- Native 程序在早期启动/受信任管理环境运行；本项目假设管理员控制 unit 目录和可执行文件。CLI 不做权限校验或用户分离。
- 服务以 supervisor 的令牌/完整性运行（通常 BootExecute 的 SYSTEM 或调用 NativeShell 的上下文）。没有 `User=`、`Group=`。
- supervisor 不限制服务可写路径；可执行路径只要求绝对盘符路径并通过 Native PE 校验，不限制安装目录。
- 命名管道使用系统默认安全描述符；不同系统配置下可能允许本地其他用户连接。没有专用 DACL。它面向本机受信任的启动环境，不应暴露为跨机器服务。
- 没有服务级资源限制、cgroup、作业对象、CPU/内存/IO 配额；服务派生的子进程不被跟踪。
- 没有服务日志隔离；服务可以访问与 supervisor 相同的文件/注册表。
- 没有跨 supervisor 重启的状态持久化；强杀 supervisor 会留下服务进程。
- 单实例锁使用文件共享冲突；它依赖 NTFS 共享模式语义。
- `BootExecute` 钩子若指向损坏的二进制会使启动停在 `smss.exe` 阶段；请保留可恢复手段（VM 快照/恢复介质）并先在测试 VM 验证。

## 13. 当前明确的未实现项

- timer、socket、mount、path、slice、scope、device、swap 等 unit 类型；
- 统一日志、服务 stdout/stderr 捕获、日志轮转；
- 环境变量（`Environment=` / `EnvironmentFile=`）、`PassEnvironment=`；
- `ExecStartPre=` / `ExecStartPost=` / `ExecReload=` / `ExecStopPost=`；
- 模板 unit（`foo@.service` 的实例化语义）、drop-in 覆盖目录；
- `WantedBy=` 的多实例/符号链接语义，alias、default target 切换；
- 服务控制组/作业对象、信号、用户切换、能力/完整性降级；
- `RestartSteps=`、启动速率限制、失败计数持久化；
- 动态并行 job、跨 supervisor 恢复/接管、无锁热升级；
- 远程/非本机 IPC 和 ACL 配置。

这些限制在 [README](../README.md#已知限制) 与 [TESTING](TESTING.md) 中有面向使用者的说明。
