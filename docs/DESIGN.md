# ntvsd 设计

## 1. 目标与边界

ntvsd 是 Windows **Native 阶段**的 init 与服务管理器：PE `Subsystem=Native (1)`，由 `smss.exe` 的阻塞式 `BootExecute` 启动，只导入 `ntdll.dll`。它只启动 Native 程序，以 systemd 的 unit 思路提供 **service** 与 **target** 两种概念，并额外提供由一个会话服务界定的 Native 交互阶段。

- 它不是 Windows 的 PID 1 init：不启动 Win32 子系统、不管理 Win32 服务或用户登录会话。
- 它在 Native 阶段存在；当会话结束或收到 `exit` 时，它停止全部 Native unit 并返回 `smss.exe`，之后 Win32 才启动。init 不会在 Win32 阶段继续驻留。
- 它不提供 timer、统一日志、socket activation、cgroup、用户切换、环境变量注入等特性。

为了保持范围小而明确，只建模两种 unit：

- **service**：一个由 init 创建并监督的 Native 主进程（simple），或一次等待完成的 Native 任务（oneshot）。
- **target**：由依赖闭包构成的分组/同步点，没有自己的进程。

`default.target` 上的 `Session=` 指定一个 `Type=simple` 的 service 作为交互会话；该服务的生命周期决定 Native 阶段何时结束。

## 2. 总体结构

```text
smss.exe
  │
  ├─ BootExecute: C:\Windows\ntvsd\ntvsd.exe init   （阻塞）
  │        │
  │        ├─ 加载 C:\Windows\ntvsd\units\*.service/*.target
  │        ├─ 启动 default.target 的依赖闭包
  │        ├─ 启动 default.target 的 Session= 会话服务
  │        ├─ 单线程事件循环：管道 I/O + 进程句柄轮询 + 命名管道服务端
  │        └─ 会话结束 / exit → 停止全部 unit → 返回
  │
  ├─ NativeShell 在会话服务中运行（作为 init 的子进程）
  │
  └─ init 返回后：smss.exe 继续正常启动 Win32 子系统
```

init 本身不再启动后台 daemon。`ntvsd.exe` 的另一个角色是 CLI：它只连接正在运行的 init，不会按需拉起 init，也不存在 `--daemon` 模式。

源码分层：

| 文件 | 职责 |
| --- | --- |
| `src/main.c` | 命令行客户端、帮助、版本、`init` 入口 |
| `src/daemon.c` | init 生命周期、单实例锁、命名管道服务端、命令分发、事件循环与交接 |
| `src/manager.c` | 启动/停止/重启事务、拓扑排序、进程监督、自动重启、会话解析与状态格式化 |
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
- 版本号唯一来源是根目录的 `VERSION`。`scripts\build.ps1` 读取并校验 SemVer 后生成 `build\generated\ntvsd_version.h`；CI 与打包脚本直接读取同一个文件。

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

`Session=` 在解析阶段校验：只允许 target，值必须是合法的 `.service` 名；service 等非 target 写 `Session=` 会产生加载错误。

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

### 5.5 Init 的启动序列

`ntvsd.exe init` 的启动事务分成三段，按以下顺序执行并打印到启动画面：

1. 启动 `default.target`，等待整个事务完成；即使某些 job 失败，仍会记录警告并继续。
2. 打印 `Starting Native session <name>.`。
3. 启动会话服务及其自己的 `Requires=` / `Wants=` 闭包。

会话服务不能直接列在 `default.target` 的 `Wants=` / `Requires=` 中（含 `WantedBy=default.target` 标记）；否则 init 在启动前报配置错误并返回 `smss.exe`。这样可以保证会话只在 `default.target` 完成后出现。输出也在会话进程创建前写完，避免 init 的启动消息与 NativeShell 横幅交错。

会话服务启动失败时，init 置位 `session_started`、打印 warning，并在随后的 tick 中识别为会话已结束；它停止所有 unit 后返回 `smss.exe`。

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
7. 停止不自动启动、不自动重试。

`exit` 和 init 的自动交接会请求所有仍活动/失败/待重启的 unit，使用同样的全量停止流程。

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

init 是单线程的。当没有命令正在处理时，它用 `NtWaitForSingleObject` 在管道事件上等待约 100 ms；超时即调用 `ntvsd_supervisor_tick()`，并在每次请求处理后再次调用。

tick 做三件事：

1. 对状态为 active 且持有句柄的 simple 服务用零超时 `NtWaitForSingleObject` 检查进程是否退出，读取退出码并关闭句柄。
   - 退出码 0：`always` → 计划重启；否则 `inactive`。
   - 非零：`failed`；`on-failure` / `always` → 计划重启。
2. 对到期且未取消的待重启 simple 服务再次执行启动。exec 再次失败时仍保持 `activating (auto-restart)` 并按 `RestartSec=` 重试。
3. 如果 init 的会话已启动，且当前不处于 active、运行中或待重启状态，设置 `session_ended` 标志。该标志会让正在等待客户端连接的管道读取立即返回，从而执行交接。

当 `shutdown_requested` 被 `ntvsd_cmd_exit()` 置位后，tick 不再处理退出或重启，避免停止过程中把服务重新拉起。

限制：如果 init 正在执行一个长时间的同步命令（例如等待一个很慢的 oneshot，或等待一个超时的 `ExecStop=`），其他服务的退出检测/自动重启会被推迟到该命令结束。单线程模型没有额外监督线程。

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

它没有 `CreateProcess` 的 Win32 句柄继承/控制台/stdio 语义；服务的 I/O 只能靠 Native API 自己完成。会话进程（NativeShell）自行打开控制台输入输出，因此能作为普通 unit 运行。

## 9. Init 生命周期与 IPC

### 进程

- 入口是 `ntvsd.exe init`，只由 `BootExecute` 调用。没有 `--daemon` 后台模式，客户端不会启动 init。
- init 初始化静态 supervisor 表，创建 `run`/`units` 目录。
- 独占打开 `C:\Windows\ntvsd\run\ntvsd.lock`，共享模式为 0；如果已被占用则打印并返回。
- 初次加载 unit 失败、`default.target` 缺失、`Session=` 配置错误等都会打印原因（`NtDisplayString`）并返回 0，让 `smss.exe` 继续启动 Win32。init 不会因为配置错误挂在启动阶段。
- 启动之后的 fatal 错误（例如无法创建管道监听）会先尝试停止所有 unit 再返回；同样不会无限挂住启动。
- init 自身不写日志文件；服务输出不被捕获。

### 会话解析与生命周期

- `ntvsd_init_resolve_session()` 找到 `default.target`，读取其 `Session=`，确认对应 unit 已安装、为 `Type=simple` 且有 `ExecStart=`，并且没有直接列为 `default.target` 的 `Wants=` / `Requires=`。
- 启动 target 后再启动会话。`session_started` 置位后，tick 会在会话不再 active-like 时设置 `session_ended`。
- `session_ended` 或显式 `EXIT` 请求会使事件循环退出。正常退出路径在返回前调用 `ntvsd_cmd_exit()` 停止全部 unit。
- init 成功停止/启动结束时返回 0；`smss.exe` 只等待该进程结束，然后继续启动 Win32。

### 管道

- 用 `NtCreateNamedPipeFile` 创建 `\Device\NamedPipe\ntvsd` 的服务端；若返回失败，再尝试 `\??\pipe\ntvsd`（兼容不同路径解析环境）。
- 管道是字节流，最大 4 个实例，输入/输出配额 4 KiB / 64 KiB，默认超时 50 秒（相对负值）。
- 服务端用重叠 `NtReadFile` + 通知事件等待客户端。重要细节：无客户端时异步读不挂起而是返回 `STATUS_PIPE_LISTENING (0xC00000B3)`；服务端保持同一个管道句柄，短暂轮询并 tick，不重建实例。
- 会话结束标志在监听循环和等待事件时都会检查；一旦置位，读取立即返回，init 不等待下一次客户端连接。
- 帧为 4 字节小端长度 + 正文。请求长度上限 `NTVSD_REQUEST_MAX=2048`；响应最多约 64 KiB。
- 单线程一次处理一个请求；处理完成后关闭该实例并创建下一个监听实例。客户端在打开失败时重试。
- 出错/客户端断开后关闭实例并重建监听；不会因为单个坏请求退出。

### 客户端

- 只在 Native 阶段连接现成 init：`NtOpenFile(\Device\NamedPipe\ntvsd, GENERIC_READ|GENERIC_WRITE|SYNCHRONIZE, FILE_SYNCHRONOUS_IO_NONALERT)`，失败则每 100 ms 重试，总共约 3 秒。
- 不会创建 init 进程；失败时打印 `ntvsd: init is not running.` 并返回 3。
- 同步发送、同步接收；解析响应首行退出码并返回之。
- `--output FILE` 额外写入响应正文。

## 10. 启动阶段集成

`smss.exe` 按顺序阻塞执行 `BootExecute` 的每个条目。init 必须自己承载整个 Native 阶段，因此不会像 0.1.0 的 `boot` 客户端那样启动后立即返回。安装器的 `-RegisterBoot` 会：

```text
BootExecute (REG_MULTI_SZ):
  autocheck autochk *
  C:\Windows\ntvsd\ntvsd.exe init
```

- 备份原 `BootExecute` 到 `C:\Windows\ntvsd\boot-execute.original.txt`；
- 替换为现有 `autocheck` 条目加 `ntvsd.exe init`；
- 移除其他非 autocheck 条目（例如 `native Hello World!`），它们应由 Native init 作为 unit 或会话启动；
- `-SessionExec` 可生成 `native-shell.service` 与带 `Session=native-shell.service` 的 `default.target`；
- 现有 `default.target` 必须已有有效的 `Session=`，否则安装器拒绝修改 `BootExecute`。

流程：

1. `smss.exe` 运行 `ntvsd.exe init`。
2. init 创建锁、加载 unit、解析会话。
3. init 启动 `default.target` 闭包，再启动会话服务。此时 NativeShell 出现，可以调用 CLI。
4. 用户退出 NativeShell，或执行 `ntvsd.exe exit`。
5. init 检测到会话结束/收到 EXIT，停止全部 unit，释放锁并返回。
6. `smss.exe` 继续启动 Win32 子系统。init 已经不存在，`ntvsd` 不会作为 Win32 服务驻留。

如果 `default.target` 缺失、`Session=` 无效，init 报告错误后立即返回；`smss.exe` 继续启动 Win32，不执行 `default.target`。如果 target 启动有失败，init 仍会尝试启动会话，方便在 NativeShell 中排查；会话失败时会停止所有 unit 后返回。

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
| 常驻进程 | PID 1（或 user manager） | 阻塞式 `BootExecute` 进程，不是 PID 1；只活到 Native 阶段结束 |
| 交互会话 | 由 getty/display manager 等管理 | `default.target` 的 `Session=` service，退出即结束 Native 阶段 |
| Win32 | 无 | 不管理；init 返回后由 `smss.exe` 启动 Win32 |
| 客户端拉起 | systemd 已常驻 | 客户端只连接已有 init，不会按需拉起 |
| 配置重载 | 显式 daemon-reload | 每条远程命令前自动重新扫描 |
| 退出 | PID 1 不退出 | 会话结束或 `exit` 后停止全部 unit 并返回 `smss.exe` |

## 12. 安全与可靠性边界

- Native 程序在早期启动/受信任管理环境运行；本项目假设管理员控制 unit 目录和可执行文件。CLI 不做权限校验或用户分离。
- 服务与会话以 init 的令牌/完整性运行（通常 BootExecute 的 SYSTEM）。没有 `User=`、`Group=`。
- 服务不限制可写路径；可执行路径只要求绝对盘符路径并通过 Native PE 校验，不限制安装目录。
- 命名管道使用系统默认安全描述符；不同系统配置下可能允许本地其他用户连接。没有专用 DACL。它面向本机受信任的启动环境，不应暴露为跨机器服务。
- 没有服务级资源限制、cgroup、作业对象、CPU/内存/IO 配额；服务派生的子进程不被跟踪，也没有孤儿收养/回收。
- 没有服务日志隔离；服务可以访问与 init 相同的文件/注册表。
- 没有跨 init 重启的状态持久化；强杀 init 会留下服务进程，且不会在 Win32 阶段接管。
- 没有接入 Windows 关机/重启通知。Windows 关机时 Native 服务的停止不经过 init 的 `ExecStop=` 流程；NativeShell 自身的 `reboot` 等命令也可能绕开 init。需要优雅交接时使用 `exit` 或结束会话。
- 单实例锁使用文件共享冲突；它依赖 NTFS 共享模式语义。
- 配置错误（target/Session 缺失等）会让 init 直接返回以继续 Win32 启动；这避免了死锁启动，但也意味着相关 Native 服务不会启动，需查看启动画面消息。
- 会话长期不结束（尤其 `Restart=always` 不断重启会话）会让 init 按设计持续阻塞 `BootExecute`，Win32 不会启动。
- `BootExecute` 钩子若指向损坏的二进制，或 unit 配置让会话永不结束，可能让系统停在 `smss.exe`/Native 阶段；请保留可恢复手段（VM 快照/恢复介质）并先在测试 VM 验证。

## 13. 当前明确的未实现项

- timer、socket、mount、path、slice、scope、device、swap 等 unit 类型；
- 统一日志、服务 stdout/stderr 捕获、日志轮转；
- 环境变量（`Environment=` / `EnvironmentFile=`）、`PassEnvironment=`；
- `ExecStartPre=` / `ExecStartPost=` / `ExecReload=` / `ExecStopPost=`；
- 模板 unit（`foo@.service` 的实例化语义）、drop-in 覆盖目录；
- `WantedBy=` 的多实例/符号链接语义，alias、default target 切换；
- 服务控制组/作业对象、信号、用户切换、能力/完整性降级；
- 子进程树跟踪、孤儿回收、init 崩溃后的接管；
- Windows 关机/重启通知、对 Win32 子系统的任何管理；
- `RestartSteps=`、启动速率限制、失败计数持久化；
- 动态并行 job、跨 supervisor 恢复/接管、无锁热升级；
- 远程/非本机 IPC 和 ACL 配置。

这些限制在 [README](../README.md#已知限制) 与 [TESTING](TESTING.md) 中有面向使用者的说明。
