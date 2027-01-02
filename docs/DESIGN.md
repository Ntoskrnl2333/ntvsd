# ntvsd 设计

## 1. 目标与边界

ntvsd 是 Windows **Native 模式**下的服务管理器。它是 PE `Subsystem=Native (1)` 的程序，由 `smss.exe` 的阻塞式 `BootExecute` 启动，只导入 `ntdll.dll`，用接近 systemd 的 unit 模型管理 Native 程序。

启动入口 `ntvsd.exe init` 只做一件事：创建自身的 `--resident` 副本，然后立即返回。这个副本成为常驻 supervisor，启动并监督服务，持续运行到显式退出或被终止。因此 `BootExecute` 的阻塞只会持续到启动副本成功，不会延伸到服务启动、服务运行或交互会话结束。

- 它不是 Windows 的 PID 1：不启动 Win32 子系统，不管理 Win32 服务或用户登录会话。
- Win32 启动与 Native 服务监督并行；supervisor 在 Win32 阶段继续存在。
- 没有 NativeShell 集成、`Session=`、交互会话或“Native 阶段结束”状态。`init` 不读取 unit，也不管理服务。
- 不提供 timer、socket activation、cgroup、用户切换、环境变量注入、服务输出捕获等特性。

只建模两种 unit：

- **service**：由 supervisor 创建并监督的 Native 主进程（`simple`），或一次等待完成的 Native 任务（`oneshot`）。
- **target**：由依赖闭包构成的分组/同步点，没有自己的进程。

`default.target` 是默认启动目标。常驻 supervisor 启动时若找到它，就启动它及其落盘/启用的依赖一次。它不决定 supervisor 的生命周期。

## 2. 总体结构

```text
smss.exe
  │
  ├─ BootExecute: ntvsd.exe init             （引导器，阻塞在 smss.exe 中）
  │     │
  │     ├─ 创建 C:\Windows\ntvsd\logs\
  │     ├─ RtlCreateUserProcess: ntvsd.exe --resident
  │     ├─ 关闭子进程句柄，记录 PID
  │     └─ 返回 0 ───────────────────────────┐
  │                                          │
  │   ntvsd.exe --resident（独立子进程）      │
  │     ├─ 获取 run\ntvsd.lock 单实例锁        │
  │     ├─ 加载 units\*.service / *.target     │
  │     ├─ 若有 default.target，启动其依赖闭包  │
  │     ├─ 监督进程、按 Restart= 重启           │
  │     ├─ 命名管道 CLI                        │
  │     └─ 追加写 logs\ntvsd.log               │
  │                                          │
  └─ smss.exe 继续启动 Win32 子系统  ←─────────┘
       与常驻 supervisor 并行运行
```

这里的“自 fork”指用 `RtlCreateUserProcess` 再创建一个自身可执行文件映像；它不是 POSIX `fork`，不继承父进程的内存状态。两个进程各自执行 `main`，由命令行参数区分 `init` 与 `--resident`。Windows 不会因为父进程退出而终止子进程；引导器也不会等待子进程结束。

`ntvsd.exe` 没有 `--daemon` 模式。除 `init` 和内部 `--resident` 外的调用都是 CLI 客户端：只连接已有 supervisor，不会按需创建后台进程。

源码分层：

| 文件 | 职责 |
| --- | --- |
| `src/main.c` | 命令行客户端、帮助、版本、`init` 引导器 |
| `src/daemon.c` | 常驻 supervisor 的启动、单实例锁、命名管道服务端、命令分发、事件循环 |
| `src/manager.c` | 启动/停止/重启事务、拓扑排序、进程监督、自动重启、状态格式化 |
| `src/unit_store.c` | 扫描 unit 目录、解析、启用标记、重载、runtime-only 保留、enable/disable |
| `src/unit_parse.c` | 纯 C、可宿主测试的 `key=value` 解析器与时间解析 |
| `src/ntio.c` | NT 文件/目录 I/O、PE 校验、进程创建/等待/终止、管道客户端、输出、调试日志 |
| `src/win32/ntvsdctl.c` | Win32 控制台管理客户端，通过 `\\.\pipe\ntvsd` 连接 supervisor |
| `include/ntapi.h` | 为避免依赖完整 NDK/phnt 而手写的最小 NT API 声明与结构定义 |
| `include/ntvsd_unit.h` | 不依赖 Windows 头的 unit 配置模型 |
| `include/ntvsd.h` | 运行时结构、常量、跨模块接口与日志声明 |

## 3. 构建与产物约束

- 使用 VS 2022+ 的 MSVC 编译器，`/TC` 按 C 编译；头文件和库来自 WDK 7.1.0（`inc/ddk`、`inc/api`、`inc/crt`、`lib/win7/...`）。
- 链接参数：`/SUBSYSTEM:NATIVE /NODEFAULTLIB /ENTRY:NtProcessStartup`（x86 为 `NtProcessStartup@4`），库为 `nt.lib`、`ntdll.lib`、`ntdllp.lib`、`BufferOverflow.lib`。
- 构建脚本在链接后验证 PE header 的 Subsystem 为 1，并检查 `dumpbin /imports` 的唯一 DLL 为 `ntdll.dll`。
- 不链接 CRT、kernel32、user32、advapi32 等。使用 ntdll 导出的老式 C 运行时（`_snprintf`、`_vsnprintf`、`strlen` 等）与手写字符串/输出辅助。
- 版本号有两个来源：根目录 `VERSION` 保存正式版，`VERSION.pre` 保存预发布版。`scripts\build.ps1` 按 `-Channel`（`stable` / `pre`，默认 `stable`）读取并校验 SemVer 后生成 `build\generated\ntvsd_version.h` 中的 `NTVSD_VERSION`；CI 与打包脚本使用同一渠道选择，打包产物内的 `VERSION` 写入本次实际包版本。

## 4. Unit 加载与重载

`ntvsd_units_reload()` 在 supervisor 启动时和每次处理远程命令前调用：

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

`Session=` 已不属于 unit 模型，不再存在于解析器中。旧文件中的该键按未知键忽略；安装器只给出警告，不自动修改旧 unit 文件。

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
- `Before=X`：本单元 → X。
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

### 5.5 引导器与 supervisor 的启动序列

`ntvsd.exe init`（引导器）：

1. 创建 `C:\Windows\ntvsd\logs\`；
2. 校验并调用 `RtlCreateUserProcess` 创建 `"C:\Windows\ntvsd\ntvsd.exe" --resident`；
3. 创建成功时关闭子进程句柄，记录 PID 并返回 0；创建失败时打印/记录原因并同样返回 0。

它不读取 unit、不获取实例锁、不等待子进程就绪，也不等待 `default.target` 或其任何服务。`smss.exe` 只看到这个短命进程结束，随后继续启动 Win32。

`ntvsd.exe --resident`（常驻 supervisor）：

1. 初始化 supervisor 表，创建 `run`、`units`、`logs` 目录并记录启动事件；
2. 独占获取 `run\ntvsd.lock`；锁冲突或无法创建时打印/记录并退出；
3. 初次加载 unit；失败时打印/记录并释放锁退出，尚未启动任何服务；
4. 若存在 `default.target`，启动一次它的整个依赖闭包，记录返回码；部分 job 失败时打印警告，supervisor 继续运行；
5. 若不存在 `default.target`，打印空闲启动消息并继续运行；
6. 运行一次 tick，记录命令循环就绪，进入监听管道和处理命令的循环。

supervisor 既不等待 Win32，也不被 Win32 等待。`default.target` 的启动由子进程在后台独立完成；父引导器退出时，服务可能还没有启动完成，因此不能用“Win32 已启动”推断服务状态。

## 6. 停止事务

停止事务用四类掩码：

- `mask`：要停止的 unit 集合。
- `hard`：显式请求的 unit，以及因 `Requires=` 被硬传播到的依赖者；它们不会因“仍被需要”而取消。
- `soft`：作为停止 target 的 `Requires=` / `Wants=` 闭包被拉入的 unit。
- 未标记的成员是显式请求的 target 自身（不是软停止），或者普通显式 service。

算法：

1. 初始 `mask` = 请求的 unit；普通 stop 时 `hard` = 请求的 unit，restart 使用 `propagate_dependents=0` 从而不硬传播。
2. 硬传播（普通 stop）：循环扫描活动/运行中/待重启且有 `Requires=` 指向 `hard` 成员的 unit，将其加入 `mask` 并标记 `hard`，重复到不动点。
3. target 闭包：把所有在 `mask` 中的 target 的 `Requires=` / `Wants=` 依赖入队；队列用 `queued` 标记去重，避免多个 target 共享依赖时重复入队挤占容量。对需要停止（非 inactive、有进程或待重启）且尚未在 `mask` 的成员加入并标记 `soft`；若加入的是 target，继续展开它的依赖。
4. 共享保护：反复扫描 `soft` 且非 `hard` 的成员；如果存在 `mask` 外的活动/运行中/待重启 unit，其 `Requires=` 或 `Wants=` 引用该成员，则把该成员从 `mask` 中移除。反复到不动点。移除一个被保留的 target 后，下一轮它成为“外部活动 unit”，从而继续保留它自己的依赖。
5. 用第 5 节的图（只看 `mask` 内节点）做拓扑排序，再逆序执行。
6. target：直接清理为 inactive 并打印；service：执行下一节的停止流程。
7. 停止不自动启动、不自动重试。

停止 `default.target` 只停止该 target 及其专属闭包，不会停止 supervisor；所有服务空闲也不会触发退出。显式 `exit` 和管道监听失败后的清理才使用全量停止事务。

## 7. 服务停止与监督

### 停止

- simple 主进程若已退出：不执行 `ExecStop=`，只清理句柄。
- 主进程仍活着，或 oneshot `RemainAfterExit=yes` 为 active：
  - 若配置 `ExecStop=`，以相同工作目录启动并等待至 `TimeoutStopSec=`（0 为无限）；超时则终止该停止命令并打印警告；非零退出打印警告。
  - 随后若主进程仍在，使用 `NtTerminateProcess` 终止并等待其结束。
- 终止主进程失败时保持 `failed` 并返回 1；成功时置 `inactive`、清 PID/错误/退出码。
- Native 进程没有标准信号；`ExecStop=` 不能替代终止，ntvsd 始终在最后终止残留主进程。
- **只跟踪直接创建的主进程**：服务自己派生的子进程不会被枚举、终止或收养。

### 轮询与自动重启

supervisor 是单线程的。没有请求处理时，它在管道事件上用 `NtWaitForSingleObject` 等待约 100 ms；超时、请求处理后以及启动目标后都会调用 `ntvsd_supervisor_tick()`。

tick 做两件事：

1. 对状态为 active 且持有句柄的 simple 服务用零超时 `NtWaitForSingleObject` 检查进程是否退出，读取退出码并关闭句柄。
   - 退出码 0：`always` → 计划重启；否则 `inactive`。
   - 非零：`failed`；`on-failure` / `always` → 计划重启。
2. 对到期且未取消的待重启 simple 服务再次执行启动。exec 再次失败时仍保持 `activating (auto-restart)` 并按 `RestartSec=` 重试。

当 `shutdown_requested` 被退出请求置位后，tick 不再处理退出或重启，避免停止过程中把服务重新拉起。tick 不再检查任何会话状态，也不会因所有服务 inactive 而请求 supervisor 退出。

限制：如果 supervisor 正在执行一个长时间的同步命令（例如等待一个很慢的 oneshot，或等待一个超时的 `ExecStop=`），其他服务的退出检测/自动重启及 CLI 响应会被推迟到该命令结束。单线程模型没有额外监督线程；这不阻塞已经开始的 Win32 启动，因为引导器父进程早已返回。

## 8. 进程创建与验证

`ntvsd_spawn()`：

1. 从 Exec 行解析可执行路径（支持引号路径）；检查绝对盘符路径。
2. `ntvsd_validate_native_image()` 读取 PE 前 8 KiB，检查：
   - `MZ`、有效 PE 签名、PE32/PE32+ 可选头；
   - `Subsystem == 1`；
   - `Machine` 与当前构建架构一致（x64: `0x8664`，x86: `0x014C`）；
   - 不是 DLL（Characteristics 不包含 `IMAGE_FILE_DLL`）。
3. 把完整 DOS 映像路径、命令行、DLL 目录（`C:\Windows\System32`）、工作目录转换为 Unicode；使用空环境块，调用 `RtlCreateProcessParameters`。`ImagePathName` 必须是完整 DOS 路径，不能只传文件名，否则子进程 PEB 中的 `ImagePathName` 会是裸文件名。
4. `RtlDosPathNameToNtPathName_U` 生成 NT 映像路径，`RtlCreateUserProcess` 创建挂起进程。
5. 再次检查返回的 `SECTION_IMAGE_INFORMATION.SubSystemType == 1`；`NtResumeThread` 启动线程，关闭线程句柄；服务启动保留进程句柄与 PID，引导器则关闭句柄后返回。
6. 释放 Unicode 字符串与进程参数。

它没有 `CreateProcess` 的 Win32 句柄继承/控制台/stdio 语义；服务的 I/O 只能靠 Native API 自己完成。服务应写入自己的文件或使用 `NtDisplayString`，不能依赖标准输出被 ntvsd 收集。

## 9. 常驻 supervisor 与 IPC

### 进程

- `init` 是 `BootExecute` 的唯一入口；`--resident` 是内部模式，由 `init` 创建。没有 `--daemon` 模式，CLI 不会创建 supervisor。
- supervisor 初始化静态表，创建 `run`、`units`、`logs` 目录并写日志。
- 独占打开 `C:\Windows\ntvsd\run\ntvsd.lock`，共享模式为 0；已被占用则打印并记录后退出。
- 初次加载 unit 失败、锁无法创建等初始化错误会让该常驻副本退出；它不会影响已经返回的引导器，Win32 仍会启动。原因写入启动画面和日志。
- 成功启动后，它不因 `default.target` 缺失、target 停止、服务失败或全部 inactive 而退出。
- 运行时致命错误（例如无法创建管道监听）会先调用 `ntvsd_cmd_exit()` 尽力停止所有 unit，再退出。
- 只有 CLI 的 `exit`、管道监听等致命错误、实例锁/初始加载失败、外部终止或系统关闭会使它结束。
- 它不捕获服务输出；自己的持久化调试日志只有 `logs\ntvsd.log`。

### 管道

- 用 `NtCreateNamedPipeFile` 创建 `\Device\NamedPipe\ntvsd` 的服务端；若返回失败，再尝试 `\??\pipe\ntvsd`（兼容不同路径解析环境）。
- 管道是字节流，最大 4 个实例，输入/输出配额 4 KiB / 64 KiB，默认超时 50 秒（相对负值）。
- 服务端用重叠 `NtReadFile` + 通知事件等待客户端。重要细节：无客户端时异步读不挂起而是返回 `STATUS_PIPE_LISTENING (0xC00000B3)`；服务端保持同一个管道句柄，短暂轮询并 tick，不重建实例。
- 帧为 4 字节小端长度 + 正文。请求长度上限 `NTVSD_REQUEST_MAX=2048`；响应最多约 64 KiB。
- 单线程一次处理一个请求；处理完成后关闭该实例并创建下一个监听实例。客户端在打开失败时重试。
- 出错/客户端断开后关闭实例并重建监听；不会因为单个坏请求退出。
- 没有会话结束标志，也没有监听循环的自动交接检查；监听持续到 `exit` 或致命错误。
- 命名管道对象带显式 DACL：只授予 `SYSTEM` 与内置 `Administrators` 完全控制（`GENERIC_ALL | FILE_ALL_ACCESS`）。其他用户即使能列出 `\\.\pipe\ntvsd` 也无法连接。

### 客户端

- 只连接现成 supervisor：`NtOpenFile(\Device\NamedPipe\ntvsd, GENERIC_READ|GENERIC_WRITE|SYNCHRONIZE, FILE_SYNCHRONOUS_IO_NONALERT)`，失败则每 100 ms 重试，总共约 3 秒。
- 不会创建 supervisor；失败时打印 `ntvsd: supervisor is not running.` 并返回 3。
- 同步发送、同步接收；解析响应首行退出码并返回之。
- `--output FILE` 额外写入响应正文。

Win32 客户端 `ntvsdctl.exe` 使用标准 Win32 API（`CreateFileW` 连接 `\\.\pipe\ntvsd`，`ReadFile`/`WriteFile` 收发同一帧协议），使用相同的命令、退出码和输出文件语义。它是普通控制台程序，只在管理员提升后的令牌下可用；没有可用的管道实例时约每 100 ms 重试，最多约 3 秒。它不会创建 supervisor，也不能运行 `init`/`--resident`。

管道由 SYSTEM 上下文中的 supervisor 创建，但设置了显式 DACL（SYSTEM 与 Administrators 完全控制），因此管理员 Win32 客户端可以连接，非管理员或其他受限令牌会被拒绝。这是当前安全边界：没有可配置 ACL、远程 IPC 或非管理员委托。

## 10. 启动阶段集成

`smss.exe` 按顺序阻塞执行 `BootExecute` 的每个条目。`ntvsd.exe init` 会阻塞到它自己创建常驻副本成功，但不会阻塞到 Native 服务或 `default.target` 完成。

安装器的 `-RegisterBoot`：

```text
BootExecute (REG_MULTI_SZ):
  autocheck autochk *
  C:\Windows\ntvsd\ntvsd.exe init
```

- 备份原 `BootExecute` 到 `C:\Windows\ntvsd\boot-execute.original.txt`；
- 保留 `autocheck`，写入 `ntvsd.exe init`；
- 移除其他非 autocheck 条目（例如 NativeShell 的 `native Hello World!`）；脚本会打印被移除的条目；
- 不再有 `-SessionExec`，不生成 `native-shell.service` 或带 `Session=` 的 `default.target`；
- 不自动删除 `C:\Windows\System32\native.exe`；需要彻底卸载 NativeShell 时另行删除。安装器会对遗留的 `default.target` 中的 `Session=` 与 `native-shell.service` 发出警告；
- 安装器发现 `ntvsd` 正在运行时会拒绝继续，因为覆盖可执行文件需要先停止常驻子进程。

流程：

1. `smss.exe` 运行 `ntvsd.exe init`。
2. 引导器创建日志目录并创建 `ntvsd.exe --resident` 子进程；拿到 PID 后关闭句柄并返回。
3. `smss.exe` 继续启动 Win32 子系统；`init` 已不存在。
4. 与此同时，常驻子进程获取锁、加载 unit、启动 `default.target`（若存在），并进入命令循环。它不等待 NativeShell，NativeShell 也不再是启动流程的一部分。
5. supervisor 在 Win32 阶段继续监督 Native 服务、写日志、服务命令管道。显式 `exit` 会先停止全部 unit 再退出；强制结束则跳过停止事务。
6. 常驻进程不会因 Win32 启动而退出，也不由 `smss.exe` 等待。

若引导器创建子进程失败，`init` 仍返回 0，Win32 继续启动；错误写入启动画面和日志。若子进程随后因锁冲突或初始 unit 加载失败退出，也只会留下日志/启动画面记录，Win32 不受影响。若 `default.target` 缺失，子进程保持空闲；若某个服务启动失败，该服务标为失败，supervisor 和其他服务继续。

## 11. 与 systemd 的有意差异

| 项目 | systemd | ntvsd |
| --- | --- | --- |
| 单元类型 | 多种 | 仅 service、target |
| 日志 | journal | 只有 `logs\ntvsd.log` 调试文本；不抓服务输出、无轮转 |
| 依赖 vs 排序 | 正交 | `Requires=` / `Wants=` 默认带“依赖先启动”的边，`Before=` / `After=` 补充 |
| 并发 | 并行 job | 单线程串行 |
| 启动事务失败 | 可能部分启动 | 同样不回滚；缺失必需依赖是启动前错误；弱依赖失败仍使命令返回 1 |
| 停止传播 | 复杂 | 硬 `Requires=` 传播 + target 闭包软停止/共享保留 |
| restart | 依赖关系中的 job 图 | service 只重启本身；target 重停闭包 |
| enable | 符号链接 | 空标记文件 |
| 常驻进程 | PID 1（或 user manager） | `BootExecute` 引导器 fork 出的子进程；不是 PID 1，跨越 Win32 阶段 |
| 交互会话 | 由 getty/display manager 等管理 | 没有；不提供 NativeShell，Native CLI 需要外部 Native 客户端，Win32 使用 `ntvsdctl.exe` |
| Win32 | 无 | 不管理；引导器返回后由 `smss.exe` 启动，与 supervisor 并行 |
| 客户端拉起 | systemd 已常驻 | 客户端只连接已有 supervisor，不会按需拉起 |
| 配置重载 | 显式 daemon-reload | 每条远程命令前自动重新扫描 |
| 退出 | PID 1 不退出 | `exit` 停止全部 unit 并结束 supervisor；target 停止或空闲不退出 |

## 12. 安全与可靠性边界

- Native 程序在早期启动/受信任管理环境运行；本项目假设管理员控制 unit 目录和可执行文件。CLI 不做逐个用户的权限校验；管道 DACL 只允许 SYSTEM 与 Administrators。
- 服务以 supervisor 的令牌/完整性运行（通常为 BootExecute 的 SYSTEM）。没有 `User=`、`Group=`。
- 服务不限制可写路径；可执行路径只要求绝对盘符路径并通过 Native PE 校验，不限制安装目录。
- 命名管道使用显式 DACL，只授予 SYSTEM 与内置 Administrators 完全控制；非管理员、未提升的受限令牌会被拒绝。没有可配置 ACL，也不应把管道暴露为跨机器服务。
- 没有服务级资源限制、cgroup、作业对象、CPU/内存/IO 配额；服务派生的子进程不被跟踪，也没有孤儿收养/回收。
- 服务可以访问与 supervisor 相同的文件/注册表，其自身输出不由 ntvsd 捕获或隔离。
- 没有跨 supervisor 重启的状态持久化；强杀 supervisor 会留下服务进程，新实例不会接管它们。
- 没有接入 Windows 关机/重启通知。系统关闭时不会保证走 `ExecStop=`；要优雅停止应显式执行 `exit`。
- 单实例锁使用文件共享冲突；它依赖 NTFS 共享模式语义。
- 引导器不等待子进程就绪或目标启动；服务启动失败只体现在 supervisor 日志/启动画面和后续 `status` 中。`default.target` 缺失、失败或被停止不会终止 supervisor。
- supervisor 的初始化错误（锁、初始 unit 目录加载）会让子进程退出，但不会挡住已返回的引导器；Win32 仍会继续启动。配置问题需要从日志或 `status` 诊断。
- `BootExecute` 钩子若指向损坏的二进制，仍可能在 `smss.exe` 阶段导致启动问题；这与服务的生命周期无关。修改前保留 VM 快照或恢复介质，并先在测试 VM 验证。
- 长时间运行的 Native 服务不会阻止 Win32；但 supervisor 的单线程同步命令（慢 oneshot、慢 `ExecStop=`）可能推迟其他服务监督和 CLI。
- 日志写入失败被忽略；日志没有大小上限、自动轮转或留存策略，长期运行需要外部清理。

## 13. 调试日志

日志文件固定为 `C:\Windows\ntvsd\logs\ntvsd.log`，安装器和两个入口都会创建 `logs` 目录。

- 追加写入，不截断已有内容；`init` 与 `--resident` 都可能写同一个文件。
- 每次调用记录一行，格式为本地时间戳 `YYYY-MM-DD HH:MM:SS.mmm`，空格后接消息，以 CRLF 结束。时间由 `NtQuerySystemTime` 获取，再经 `RtlSystemTimeToLocalTime` 和 `RtlTimeToTimeFields` 转换；不写 UTC 时间。
- 消息缓冲为 2048 字节，整条记录缓冲为 2304 字节；过长内容会被截断。命令响应正文可能包含换行，因此记录中会出现没有独立时间戳的后续行。
- 覆盖的事件：`init` 创建副本成功/失败与 PID；supervisor 启动、锁获取、初次加载的 unit 数量、`default.target` 的启动与返回码、无目标的空闲启动、命令循环就绪、退出；服务启动 PID、启动/加载失败、oneshot 退出状态、主进程退出码、停止、`ExecStop` 告警、重启调度、target 激活；管道命令、返回码和响应正文；若干错误路径。
- 日志只记录 ntvsd 自身事件，不捕获服务 stdout/stderr，也不写 Windows 事件日志。
- 日志是尽力而为的：创建目录、打开文件或写入失败不会阻止引导器返回，也不会阻止 supervisor 启动或退出；没有日志级别、日志过滤和自动轮转。

## 14. 当前明确的未实现项

- timer、socket、mount、path、slice、scope、device、swap 等 unit 类型；
- 统一的 Windows 事件日志/服务日志、服务 stdout/stderr 捕获、日志级别、日志轮转与留存；
- 环境变量（`Environment=` / `EnvironmentFile=`）、`PassEnvironment=`；
- `ExecStartPre=` / `ExecStartPost=` / `ExecReload=` / `ExecStopPost=`；
- 模板 unit（`foo@.service` 的实例化语义）、drop-in 覆盖目录；
- `WantedBy=` 的多实例/符号链接语义，alias、default target 切换；
- 服务控制组/作业对象、信号、用户切换、能力/完整性降级；
- 子进程树跟踪、孤儿回收、supervisor 崩溃后的接管；
- Windows 关机/重启通知、对 Win32 子系统的任何管理；
- `RestartSteps=`、启动速率限制、失败计数持久化；
- 动态并行 job、跨 supervisor 恢复/接管、无锁热升级；
- 远程/非本机 IPC 和可配置 ACL、NativeShell 会话宿主。

这些限制在 [README](../README.md#已知限制) 与 [TESTING](TESTING.md) 中有面向使用者的说明。
