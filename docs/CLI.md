# ntvsd CLI 参考

`ntvsd.exe` 同时是阻塞式 Native 阶段 init 与命令行客户端。`BootExecute` 调用 `ntvsd.exe init` 启动 init；其余命令作为客户端连接已经运行的 init：

```text
Usage: ntvsd [--output FILE] COMMAND [UNIT...]
       ntvsd init
```

客户端不会按需启动 init，也不会启动任何后台 supervisor。管道不存在时，客户端等待约 3 秒后打印 `ntvsd: init is not running.` 并返回 3。`init` 只应由 `BootExecute` 运行；它不会自行脱离当前进程。

`--output FILE`（别名 `-o FILE`、`--output=FILE`）把**响应正文**额外写到指定文件（覆盖已有内容）。文件路径必须是绝对盘符路径；写入失败返回 4。启动画面的输出仍然会打印。

## 1. 命令表

| 命令 | 参数 | 说明 |
| --- | --- | --- |
| `start UNIT...` | 1–16 个 unit | 启动请求 unit 及其 `Requires=` / `Wants=` 闭包。 |
| `stop UNIT...` | 1–16 个 unit | 停止请求 unit；对 `Requires=` 依赖者与 target 专属闭包执行传播。 |
| `restart UNIT...` | 1–16 个 unit | 停止再启动请求 unit；service 的重启不硬传播到依赖者。 |
| `status [UNIT...]` | 0–16 个 unit | 无参数：init 摘要、Native 会话状态与全部 unit 列表；带参数：每个 unit 的详细信息。 |
| `is-active UNIT...` | 1–16 个 unit | 每个 unit 输出一行状态词；全部为 `active` 才返回 0，否则返回 3。 |
| `list-units` | 无 | 列出已加载 unit、状态、PID、描述（包括仍在运行的 runtime-only 单元）。 |
| `list-unit-files` | 无 | 列出安装的 unit、类型、enabled/disabled、描述（不显示已删除而仅驻留内存的单元）。 |
| `enable UNIT` | 1 个 unit | 根据 `[Install] WantedBy=` / `RequiredBy=` 创建标记文件，然后重新加载。 |
| `disable UNIT` | 1 个 unit | 删除指向该 unit 的启用标记文件，然后重新加载。 |
| `is-enabled UNIT` | 1 个 unit | 输出 `enabled`（退出码 0）或 `disabled`（退出码 1）。 |
| `daemon-reload`（别名 `reload`） | 无 | 重新读取 unit 文件与启用标记；输出加载数量和坏 unit 的错误。 |
| `ping` | 无 | init 存活检查，响应 `pong`。 |
| `exit`（别名 `manager-exit`） | 无 | 按依赖顺序停止所有活动/失败/待重启 unit（包括会话服务），结束 Native 阶段并退出 init。 |
| `help` / `--help` / `-h` | 无 | 本地打印帮助，不连接 init。 |
| `version` / `--version` | 无 | 本地打印版本，不连接 init。 |
| `init` | 无 | 作为阻塞式 Native init 运行；由 `BootExecute` 调用。 |

未知命令返回 2。

## 2. 退出码

普通命令（除 `is-active` / `is-enabled` 外）：

| 码 | 含义 |
| --- | --- |
| `0` | 成功。对 `start`，闭包中所有 job 成功（弱依赖的失败也会使整条命令返回 1，虽然 target 仍可能 active）；对 `exit`，全部停止成功并已退出。 |
| `1` | unit 操作/加载/配置错误，或启动闭包中有 job 失败；错误正文说明原因。 |
| `2` | 本地或 init 侧用法错误（未知命令、缺少参数、参数过多、非法请求）。 |
| `3` | 客户端无法连接或与 init 通信（init 未运行、管道错误、超时）。 |
| `4` | `--output` 文件写入失败。 |

特殊返回值：

- `is-active`：全部 `active` 返回 0；否则返回 3；调用参数不合法返回 2。
- `is-enabled`：`enabled` 返回 0；`disabled` 或找不到 unit 返回 1。

`start` 的输出逐项打印成功/失败。只要闭包中任一 job 失败，即使弱依赖所在 target 仍然变为 `active`，命令也返回 1。

## 3. init 生命周期

- **启动入口**：只有 `BootExecute` 的 `C:\Windows\ntvsd\ntvsd.exe init` 条目会启动 init。客户端不负责启动它，也不存在 `--daemon` 模式。
- **阻塞**：init 本身就是 `BootExecute` 等待的进程。它启动 `default.target`、再启动 `default.target` 的 `Session=` 服务，然后进入命令循环；在此之前 `smss.exe` 不会继续。Native 阶段因此由 init 的生命周期覆盖。
- **单实例**：init 启动时独占打开 `C:\Windows\ntvsd\run\ntvsd.lock`（共享模式为 0）。第二个实例会打印 `ntvsd init: another ntvsd init is already running.` 并返回。
- **运行时状态**：只保存在 init 内存中。没有跨 init 重启的恢复/接管。
- **会话结束**：`Session=` 指定的服务退出且没有待执行的重启，或 `stop` 了该服务时，init 停止全部 unit、打印 `Native session ended.` 等消息并退出。若会话配置了 `Restart=always` / `on-failure` 并成功重启，init 继续。
- **显式退出**：`exit` 停止所有非 inactive unit（包括会话服务），然后 init 退出。NativeShell 自带的 `exit` 命令只结束会话服务，init 随后执行同样的自动交接。
- **安全回退**：`default.target` 不存在、缺少 `Session=`、会话服务缺失或不是 `Type=simple` 时，init 在启动画面报告原因后返回，`smss.exe` 继续启动 Win32。
- **自动重载**：每次处理启动、停止、状态、启用等命令前都会重新扫描 `units\` 和启用标记，不需要单独的 `daemon-reload`；该命令保留用于显式重载并查看坏 unit。
- **不驻留 Win32 阶段**：init 退出后，`ntvsd.exe` 不管理任何 Win32 服务，也不会在 Win32 启动后自动重新出现。要再次运行 Native 阶段，需要重新启动系统。

init 的路径固定在 `C:\Windows\ntvsd\ntvsd.exe`，会话服务的 `ExecStart=` 必须指向 Native 可执行文件。

## 4. NativeShell 使用提示

NativeShell v0.14.1 的 `RtlCliGetLine` 使用 8 位 `CHAR CurrentPosition`（见 `input.c`）。键入命令超过 127 个字符时，它的行缓冲位置会溢出，导致传给子进程的命令被截断或参数丢失。这不是 ntvsd 的限制。

建议：

- 保持每条命令短于约 127 个字符；输出到短路径，例如 `--output C:\t\status.txt`。
- 避免在一条命令里写超过 3–4 个较长 unit 名。
- 需要复杂操作时，分解为多条短命令。

## 5. IPC 协议

客户端与 init 通过 Native 命名管道通信：

- 服务端创建：`\Device\NamedPipe\ntvsd`（备用路径 `\??\pipe\ntvsd` 也会尝试创建）
- 客户端连接：`\Device\NamedPipe\ntvsd`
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

服务端按字节流读取；在监听态下使用重叠 `NtReadFile` 事件等待并轮询 tick，不持有多个线程。响应通过重叠 `NtWriteFile` 发回。会话结束标志会让阻塞的读取提前返回，以便 init 立即执行交接，而不必等待下一个客户端连接。

## 6. 输出

- 默认使用 `NtDisplayString` 打印到启动画面（NativeShell 当前显示的就是这个启动屏幕）。
- 不使用 Win32 控制台，没有 stdout/stderr 句柄或 ANSI 颜色。
- 输出较长时按行分块写入，避免超过 `NtDisplayString` 的舒适长度。
- init 的启动输出在会话服务启动前打印；命令响应由客户端打印。
- `--output FILE` 仅写响应正文（不含第一行的退出码），可用于 VM 测试收集和脚本化调用。
- 没有统一日志；init 不写日志文件，服务输出也不被捕获。
