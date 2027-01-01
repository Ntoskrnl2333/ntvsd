# ntvsd CLI 参考

`ntvsd.exe` 有三个角色：

- `ntvsd.exe init`：`BootExecute` 入口。创建常驻副本后立即返回。
- `ntvsd.exe --resident`：常驻 supervisor（内部模式），启动 `default.target`（若存在）、监督 Native 服务并服务命令管道。
- 其他参数：CLI 客户端，只连接已有的常驻 supervisor。

`ntvsdctl.exe` 是随包提供的 Win32 控制台管理客户端（普通 Win32 进程），通过 `\\.\pipe\ntvsd` 连接同一个常驻 supervisor，命令与退出码与 `ntvsd.exe` 的远程 CLI 一致。它不会按需启动 supervisor，也不支持 `init` / `--resident` 这两个 Native 角色。管道 DACL 只授予 SYSTEM 与内置 Administrators，因此 `ntvsdctl.exe` 需要从管理员提示符运行。

`BootExecute` 只调用 `init`。CLI 不会按需启动 supervisor，也不会启动任何后台进程；找不到管道时，等待约 3 秒后打印 `ntvsd: supervisor is not running.` 并返回 3。

```text
Usage: ntvsd [--output FILE] COMMAND [UNIT...]
       ntvsd init
```

`--output FILE`（别名 `-o FILE`、`--output=FILE`）把**响应正文**额外写到指定文件（覆盖已有内容）；`ntvsd.exe` 与 `ntvsdctl.exe` 都支持，写入失败返回 4。`ntvsd.exe` 的路径必须是绝对盘符路径；`ntvsdctl.exe` 使用普通 Win32 文件路径。启动画面的输出仍然会打印。

由于引导器已经 fork 出常驻副本，Win32 启动后 `ntvsd.exe` 不能由 Win32 PowerShell 直接执行（Win32 进程不能启动 Native 映像）。Windows 桌面阶段请使用 `ntvsdctl.exe`（见第 6 节）；`ntvsd.exe` 的 CLI 只能由另一个 Native 进程调用。本项目不再附带 NativeShell。

## 1. 命令表

| 命令 | 参数 | 说明 |
| --- | --- | --- |
| `start UNIT...` | 1–16 个 unit | 启动请求 unit 及其 `Requires=` / `Wants=` 闭包。 |
| `stop UNIT...` | 1–16 个 unit | 停止请求 unit；对 `Requires=` 依赖者与 target 专属闭包执行传播。 |
| `restart UNIT...` | 1–16 个 unit | 停止再启动请求 unit；service 的重启不硬传播到依赖者。 |
| `status [UNIT...]` | 0–16 个 unit | 无参数：supervisor 摘要与全部 unit 列表；带参数：每个 unit 的详细信息。 |
| `is-active UNIT...` | 1–16 个 unit | 每个 unit 输出一行状态词；全部为 `active` 才返回 0，否则返回 3。 |
| `list-units` | 无 | 列出已加载 unit、状态、PID、描述（包括仍在运行的 runtime-only 单元）。 |
| `list-unit-files` | 无 | 列出安装的 unit、类型、enabled/disabled、描述（不显示已删除而仅驻留内存的单元）。 |
| `enable UNIT` | 1 个 unit | 根据 `[Install] WantedBy=` / `RequiredBy=` 创建标记文件，然后重新加载。 |
| `disable UNIT` | 1 个 unit | 删除指向该 unit 的启用标记文件，然后重新加载。 |
| `is-enabled UNIT` | 1 个 unit | 输出 `enabled`（退出码 0）或 `disabled`（退出码 1）。 |
| `daemon-reload`（别名 `reload`） | 无 | 重新读取 unit 文件与启用标记；输出加载数量和坏 unit 的错误。 |
| `ping` | 无 | supervisor 存活检查，响应 `pong`。 |
| `exit`（别名 `manager-exit`） | 无 | 按依赖顺序停止所有活动/失败/待重启 unit，然后退出常驻 supervisor。 |
| `help` / `--help` / `-h` | 无 | 本地打印帮助，不连接 supervisor。 |
| `version` / `--version` | 无 | 本地打印版本，不连接 supervisor。 |
| `init` | 无 | boot 引导器：fork `--resident` 副本后立即返回。 |
| `--resident` | 无 | 直接在当前 Native 阶段运行常驻 supervisor（内部模式，由 `init` 使用）。 |

未知命令返回 2。

## 2. 退出码

普通命令（除 `is-active` / `is-enabled` 外）：

| 码 | 含义 |
| --- | --- |
| `0` | 成功。对 `start`，闭包中所有 job 成功（弱依赖的失败也会使整条命令返回 1，虽然 target 仍可能 active）；对 `exit`，全部停止成功并已退出。 |
| `1` | unit 操作/加载/配置错误，或启动闭包中有 job 失败；错误正文说明原因。 |
| `2` | 本地或 supervisor 侧用法错误（未知命令、缺少参数、参数过多、非法请求）。 |
| `3` | 客户端无法连接或与 supervisor 通信（supervisor 未运行、管道错误、超时）。 |
| `4` | `--output` 文件写入失败。 |

特殊返回值：

- `is-active`：全部 `active` 返回 0；否则返回 3；调用参数不合法返回 2。
- `is-enabled`：`enabled` 返回 0；`disabled` 或找不到 unit 返回 1。

`start` 的输出逐项打印成功/失败。只要闭包中任一 job 失败，即使弱依赖所在 target 仍然变为 `active`，命令也返回 1。

## 3. 引导与 supervisor 生命周期

### `init` 引导器

- `BootExecute` 只调用 `C:\Windows\ntvsd\ntvsd.exe init`。
- 引导器创建日志目录，使用 `RtlCreateUserProcess` 启动 `C:\Windows\ntvsd\ntvsd.exe --resident`，记录子进程 PID，关闭本地进程句柄并 **立即返回**。
- 它不等待子进程取得锁或创建管道，也不等待 `default.target` 启动完成。父进程退出后 `smss.exe` 继续启动 Win32。
- 子进程创建失败时，引导器记录原因并返回 0，让 Win32 继续启动；不会把启动卡住。
- `init` 是短命进程，不是常驻 supervisor，也不会管理服务。

### `--resident` supervisor

- 启动时独占打开 `C:\Windows\ntvsd\run\ntvsd.lock`（共享模式为 0）；第二个实例会记录错误并退出。
- 加载 `C:\Windows\ntvsd\units\`。若存在 `default.target`，启动它及其 `Requires=` / `Wants=` 闭包，否则保持空闲。
- 然后进入命令循环，监督服务并服务管道，一直运行到 `exit`、被终止或系统关闭。
- Win32 启动、`default.target` 停止、所有服务退出都不会自动结束 supervisor。
- `status` 的无参数输出以 `ntvsd supervisor: running` 开头。
- `exit` 停止所有非 inactive unit（包括 target）并结束 supervisor；它不会停止 Win32，也不会再返回 `smss.exe`（那个父进程早已退出）。

### 日志

- 持久化文件：`C:\Windows\ntvsd\logs\ntvsd.log`，追加写入。
- 每次日志调用以本地时间戳 `YYYY-MM-DD HH:MM:SS.mmm` 开头；命令响应正文可含换行，后续行没有独立时间戳。
- 引导器进程会记录启动子进程的结果；常驻 supervisor 记录启动、锁、unit 加载、目标启动结果、命令循环、错误和退出。
- 服务启动/失败/退出/停止/重启调度、`ExecStop` 警告也会记录。
- 每次命令管道请求都会记录请求文本、退出码和响应正文；正文超过日志行缓冲（约 2 KiB）时会被截断。
- 日志只记录 ntvsd 自身，不捕获 Native 服务的 stdout/stderr；Native 服务应自行写文件或使用显示。
- 无自动轮转、无日志级别配置。写入失败不会影响服务监督。

### 配置重载

- 每次处理启动、停止、状态、启用等命令前都会重新扫描 `units\` 和启用标记，不需要单独的 `daemon-reload`；该命令保留用于显式重载并查看坏 unit。

## 4. IPC 协议

客户端与 supervisor 通过 Native 命名管道通信：

- 服务端创建：`\Device\NamedPipe\ntvsd`（备用路径 `\??\pipe\ntvsd` 也会尝试创建）
- Native 客户端连接：`\Device\NamedPipe\ntvsd`；Win32 客户端连接：`\\.\pipe\ntvsd`
- 单实例、字节流、最大 4 个 pipe 实例、服务端一次只处理一个请求；客户端在 open 失败时每 100 ms 重试，最多约 3 秒。
- 帧格式（小端 `ULONG` 长度前缀）：

请求：

```text
u32 request_length
request_length bytes: "COMMAND arg1 arg2 ..."
```

响应：

```text
u32 response_length
response_length bytes: "<exitcode>\n<human-readable body>"
```

请求总长必须小于 2048 字节，正文缓冲区约 64 KiB。命令名和参数以空白分隔，参数最长为 79 字节，最多 16 个 unit 参数。协议文本按 ASCII 处理。

服务端按字节流读取；在监听态下使用重叠 `NtReadFile` 事件等待并轮询 tick，不持有多个线程。响应通过重叠 `NtWriteFile` 发回。

管道由常驻 supervisor 在 SYSTEM 上下文创建，并显式设置 DACL：只授予 `SYSTEM` 与内置 `Administrators` 组完全控制（`GENERIC_ALL | FILE_ALL_ACCESS`），不授予其他用户。Win32 管理员（提升后的令牌）可通过 `ntvsdctl.exe` 或自备 `NamedPipeClientStream` 客户端连接；非管理员用户或未提升的受限令牌会被拒绝。DACL 不可配置，也不支持远程/跨机器 IPC。

## 5. 输出

- `ntvsd.exe` 默认使用 `NtDisplayString` 打印到启动画面；不使用 Win32 控制台，没有 stdout/stderr 句柄或 ANSI 颜色。
- `ntvsdctl.exe` 是普通 Win32 控制台程序：响应正文写到 stdout，错误（连接失败、参数错误、输出文件写入失败）写到 stderr。
- 输出较长时按行分块写入，避免超过 `NtDisplayString` 的舒适长度。
- 引导器的启动消息在子进程创建前后打印；常驻 supervisor 的启动输出由子进程打印。`init` 返回后 Win32 可能很快接管屏幕，因此完整调试信息应以 `logs\ntvsd.log` 为准。
- `--output FILE` 仅写响应正文（不含第一行的退出码），可用于 Native 客户端做脚本化调用。
- 没有统一的服务日志；ntvsd 自己的持久化日志只有 `logs\ntvsd.log`。

## 6. Win32 客户端 `ntvsdctl.exe`

`ntvsdctl.exe` 与 `ntvsd.exe` 一起安装到 `C:\Windows\ntvsd\`，每个架构的发布包只包含匹配的 Win32 客户端。它是普通 `Subsystem=Windows` 控制台程序，由 Visual Studio / Windows SDK 构建，不需要 NativeShell，也不会加载 `ntvsd.exe`。

```powershell
# 必须从管理员 PowerShell / 终端运行
C:\Windows\ntvsd\ntvsdctl.exe ping
C:\Windows\ntvsd\ntvsdctl.exe status
C:\Windows\ntvsd\ntvsdctl.exe start hello.target
C:\Windows\ntvsd\ntvsdctl.exe stop hello.target
C:\Windows\ntvsd\ntvsdctl.exe enable hello.service
C:\Windows\ntvsd\ntvsdctl.exe exit
```

- 支持的远程命令：`start`、`stop`、`restart`、`status`、`is-active`、`list-units`、`list-unit-files`、`enable`、`disable`、`is-enabled`、`daemon-reload`（`reload`）、`ping`、`exit`（`manager-exit`）；`help` 与 `version` 在本地处理。
- 退出码与 `ntvsd.exe` 相同：0 成功；1 unit/操作错误；2 用法错误（包括 `start`/`stop`/`restart` 缺少 unit）；3 无法连接 supervisor（supervisor 未运行、不是管理员而被 DACL 拒绝、管道错误）；4 `--output` 写入失败。
- 管道不存在或正在重建时约每 100 ms 重试一次，最多约 3 秒；`ntvsdctl.exe` 不会启动 supervisor。
- `--output FILE` 写入响应正文；正文同时打印到 stdout。
- 它不能执行 `init` 或 `--resident`（这两个只属于 Native `ntvsd.exe`），也不能在 Win32 中直接运行 `ntvsd.exe`。
