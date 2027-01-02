# ntvsd unit 参考

ntvsd 只有两种 unit：`service`（运行 Native 进程）与 `target`（聚合与同步）。没有 timer、socket、mount、slice、path、automount 等类型。

## 1. 位置、名称与语法

单元文件位于：

```text
C:\Windows\ntvsd\units\
```

- 文件名必须以 `.service` 或 `.target` 结尾，匹配时为 ASCII 大小写不敏感。
- 名称只允许 ASCII 字母、数字、`_`、`-`、`.`、`@`；长度 8–79 字节；不允许 `..` 和路径分隔符。
- 文件按 ASCII 文本解析；每行是 `key=value`。空行、以 `#` 或 `;` 开头的行忽略；**不支持行内注释和反斜杠续行**。
- 单个 unit 文件必须小于 16 KiB。最多加载 128 个 unit；每个依赖列表最多 24 个条目。
- 未知段（section）和未知键被忽略。`[Service]` 出现在 target 中会报加载错误；service 没有 `ExecStart=` 也会报错。
- 单元加载错误不会阻止其他 unit 加载；该 unit 在列表中显示 `bad`，启动它会失败并带出原因。

依赖与排序键（`Requires=`、`Wants=`、`Before=`、`After=`、`Conflicts=`、`WantedBy=`、`RequiredBy=`）用空格分隔多个完整 unit 名；可以写多行，效果是追加。`WantedBy=` 与 `RequiredBy=` 只能引用 `.target`。

## 2. `[Unit]`

| 键 | 说明 |
| --- | --- |
| `Description=` | 显示在 `status` / 列表中的描述，最长 199 个 ASCII 字符。 |
| `Requires=` | 强依赖。启动时递归拉入；缺失或启动失败会使依赖者失败。 |
| `Wants=` | 弱依赖。启动时递归拉入；失败不会阻止依赖者继续。 |
| `Before=` | 本单元应先于列出的单元启动。只有列出的单元也在同一事务中时才产生边。 |
| `After=` | 本单元应在列出的单元之后启动。只有列出的单元也在同一事务中时才产生边。 |
| `Conflicts=` | 冲突关系（对称）。同一启动事务内冲突直接报错；与已活动单元冲突时先停止对方。 |

### 依赖与排序规则

启动闭包由请求的 unit 加上传递的 `Requires=`、`Wants=` 组成。ntvsd 为事务中的边建立有向图：

- 每个已解析的 `Requires=` / `Wants=` 依赖产生一条 **依赖 → 依赖者** 的边（依赖先启动）。
- `After=X` 产生 `X → 本单元`；`Before=X` 产生 `本单元 → X`。
- 重复边合并；任何环都会在任何启动动作发生前使整个事务失败。

> 这是有意相对 systemd 的简化：systemd 中“依赖拉入”和“排序”是正交的；ntvsd 默认让依赖先于依赖者启动，方便单线程确定顺序。

缺失的 `Requires=` 在整个启动闭包扫描阶段就报错，不会先启动任何 unit。缺失的 `Wants=` 给出警告并忽略。若某个已包含的依赖 job 失败，所有 `Requires=` 它的后续 job 会被标记失败（不创建进程）；仅 `Wants=` 它的 job 仍会继续。只要闭包中任一 job 失败，启动命令的退出码就是非零，即使弱依赖所属的 target 最终可以变为 `active`。

`Conflicts=` 在同一事务的任意两个成员之间发现时，事务在改变任何状态前失败。对事务外的活动冲突单元，ntvsd 先执行一次带传播的停止，成功后才启动事务。

### `default.target` 与常驻 supervisor

`default.target` 是默认启动目标，没有 `Session=` 或“会话服务”概念。常驻 `--resident` supervisor 在启动时若找到 `default.target`，就启动它及其 `Requires=` / `Wants=` 闭包一次；之后继续监督 unit 并等待命令。

- `ntvsd.exe init` 只是 BootExecute 引导器：创建日志目录、启动自身的 `--resident` 副本并立即返回。它不等待 supervisor 就绪，也不等待 `default.target`。
- 找不到 `default.target` 时，supervisor 记录空闲启动并继续驻留；不会报致命错误，也不会退出。
- `default.target` 启动失败只影响该次启动事务；supervisor 仍保持常驻。target 停止或所有服务退出也不会结束 supervisor。
- `default.target` 不需要 `[Install]` 段。旧 unit 中的 `Session=` 现在按未知键忽略；安装器会对此和遗留的 `native-shell.service` 发出警告，但不会自动改写或删除这些文件。
- 需要 CLI 时，Win32 下使用管理员 `ntvsdctl.exe`，或在 Native 进程中使用 `ntvsd.exe` 的 CLI 连接 supervisor 的命名管道；ntvsd 不提供 shell，也不依赖 NativeShell。

supervisor 持续运行到显式 `exit`、遇到管道监听等致命错误、被终止或系统关闭。其退出语义见下文“supervisor 退出”。

## 3. `[Service]`

只对 `.service` 有效。

| 键 | 值 / 默认 | 说明 |
| --- | --- | --- |
| `Type=` | `simple`（默认）或 `oneshot` | simple 一旦进程创建成功即视为启动成功；oneshot 要等待进程退出。 |
| `ExecStart=` | 必填，只能出现一次 | 绝对可执行路径，后接可选参数；路径可写成 `"C:\Program Files\x.exe"`。 |
| `ExecStop=` | 可选，只能出现一次 | 停止服务时运行的 Native 可执行文件；路径与参数规则同 `ExecStart=`。 |
| `RemainAfterExit=` | `no`（默认） / `yes` | 仅用于 oneshot：退出码 0 后保持 `active`，否则回到 `inactive`。 |
| `Restart=` | `no`（默认）、`on-failure`、`always` | 仅用于 simple。oneshot 配置任何非 `no` 值都会报加载错误。 |
| `RestartSec=` | 默认 `100ms` | 自动重启前的延迟；见下方时间格式。 |
| `TimeoutStartSec=` | 默认 `30` 秒 | oneshot 等待退出的上限；`0` 表示无限等待。simple 不使用该值。 |
| `TimeoutStopSec=` | 默认 `15` 秒 | 等待 `ExecStop=` 完成的上限；`0` 表示无限等待。 |
| `WorkingDirectory=` | 默认 `C:\Windows\System32` | `ExecStart=` 与 `ExecStop=` 的工作目录；必须是绝对盘符路径。 |

时间格式：无单位表示秒（`5`、`1.5`），也可写 `s` 或 `ms`。小数毫秒向下取整；不接受 `m`、`h`、负数或空白。

未知键忽略；除 `ExecStart=` / `ExecStop=` 会拒绝重复外，其他标量键最后一次出现生效。

### 进程环境

- 只允许 Native 映像：PE `Subsystem=1`、与 ntvsd 当前架构一致、不是 DLL。校验在创建子进程前完成，`RtlCreateUserProcess` 返回后再检查一次。
- 子进程使用空环境块；没有 `Environment=`。
- 子进程由 `RtlCreateUserProcess` 创建，随后 `NtResumeThread`。没有标准输入输出重定向；ntvsd 不捕获服务输出。
- 服务若要观测，请写给自己的文件或使用 `NtDisplayString`。
- 启动失败（不可读、非 Native、错架构、DLL、`RtlCreateUserProcess` 错误）会把服务置为 `failed` 并记录简短错误原因。

### `Type=simple`

1. 启动 job 创建进程成功后立即返回，状态为 `active (running)`，显示 PID。
2. supervisor 轮询进程句柄检测退出：
   - 退出码 0：`Restart=always` 时进入 `activating (auto-restart)`，否则 `inactive`。
   - 非零退出码：`failed`；若 `Restart=on-failure` 或 `always`，进入 `activating (auto-restart)`。
3. 自动重启在 `RestartSec=` 之后再次执行启动；再次 exec 失败也会按策略继续重试。
4. `stop` 会取消待执行的重启，终止主进程，回到 `inactive` 并清空错误。

`Restart=always` / `on-failure` 没有次数/频率上限；快速崩溃的服务会按 `RestartSec=` 周期性重启。

### `Type=oneshot`

1. 启动 job 创建进程并等待退出，最长 `TimeoutStartSec=`。
2. 退出码 0 且 `RemainAfterExit=no`：启动 job 成功，最终状态 `inactive`（`start` 仍算成功）。
3. 退出码 0 且 `RemainAfterExit=yes`：最终状态 `active (exited)`；没有主进程/PID。
4. 非零退出码或超时：`failed`。超时会先终止仍运行的子进程。
5. 对 `RemainAfterExit=yes` 执行 `stop` 时会运行 `ExecStop=`（若配置），随后回到 `inactive`。

### 停止与 `ExecStop=`

`stop` 处理服务时：

- 如果主进程已经自行退出，不会运行 `ExecStop=`，只清理句柄并回到 `inactive`。
- 如果 simple 主进程仍活着，或 oneshot 的 `RemainAfterExit=yes` 仍为 `active`：
  - 配置了 `ExecStop=`：启动它并等待至 `TimeoutStopSec=`；超时会终止这个停止命令，退出码非零给出警告。
  - 随后如果主进程仍然存在，ntvsd 使用 `NtTerminateProcess` 终止它。
- _Native 程序没有可用的 SIGTERM 语义_，因此 `ExecStop=` 是保存/通知手段；真正结束主进程由 ntvsd 负责。
- 主进程无法终止时服务保持 `failed`，`stop` 返回失败。
- ntvsd 只跟踪它直接创建的主进程，不枚举或自动终止服务自己派生的子进程。

## 4. `[Install]`

| 键 | 说明 |
| --- | --- |
| `WantedBy=` | 一个或多个 target 名；`enable` 时在 `<target>.wants\` 下创建以本 unit 命名的空标记文件。 |
| `RequiredBy=` | 一个或多个 target 名；`enable` 时在 `<target>.requires\` 下创建标记文件。 |

`enable UNIT`：

- 要求 `UNIT` 已加载且没有加载错误；
- 要求所列 target 已安装、是合法 target 且没有加载错误；
- 先校验全部 `WantedBy=` / `RequiredBy=` target，全部可用后才创建目录 `C:\Windows\ntvsd\units\<target>.wants\` 或 `.requires\` 和空标记文件；坏 target 不会留下部分启用标记；
- 重复 enable 是幂等的；没有任何 `WantedBy=` / `RequiredBy=` 时报错；
- 完成后 supervisor 重新加载 unit，标记文件成为该 target 的 `Wants=` / `Requires=` 条目。

`disable UNIT` 移除该 unit 的已知 target 标记，并扫描 `units\` 下所有 `.wants` / `.requires` 目录删除指向本 unit 的标记文件。即使 target 文件已删除，也能清理残留标记；通过扫描删除的标记也会计入“已移除”，不会误报“未启用”。标记文件不是符号链接，跨文件系统/权限环境更简单。

`is-enabled` 对当前已加载 target 的标记文件做检查：任一处存在即 `enabled`（退出码 0），否则 `disabled`（退出码 1）。

## 5. 启动、目标与停止语义

### 启动

请求的 unit 和所有 `Requires=` / `Wants=` 组成闭包。执行顺序是上述依赖/排序图的拓扑序。已经 `active` 的 unit 会被跳过，但闭包中尚未活动的依赖仍会启动（对已活动的 target 再次 start 也会处理其闭包）。

- target 启动成功：状态 `active`，没有进程。
- 普通失败：该 job 标为失败，错误逐项打印；不自动回滚此前已经启动的 unit。
- 依赖阻断：`Requires=` 依赖的 job 失败时，依赖者不创建进程并标为 `failed`。

### 停止

- 对显式停止的 unit，以及因停止其 `Requires=` 依赖而被传播到的 unit，执行 **硬停止**，不会因被别处需要而取消。
- target 被停止时，还会把其 `Requires=` / `Wants=` 闭包中仍不处于 `inactive` 的成员加入 **软停止**。软停止成员若仍被停止集合之外的某个活动/待重启/运行中 unit 通过 `Requires=` 或 `Wants=` 引用，则被保留；否则停止。反复计算直到稳定，所以保留某个 target 时也会保留它的依赖。
- 停止顺序是启动图的逆拓扑序：依赖者先于被依赖者；target 先于其拉入的服务。
- 如果显式请求停止的 target 已经 `inactive`，不会打印停止行；显式请求停止的 inactive service 会打印 `Unit ... is not active.` 并返回 0。
- 停止失败（主进程不可终止）返回非零并把服务置为 `failed`。

### `restart`

`restart UNIT...` 只重启请求的 unit，不硬传播到要求它们的其他服务：

- 对 target，按上面的 target 规则停止其专属闭包，然后重新启动 target（包括闭包）。
- 对 service，只停止该服务本身，再启动它；依赖者保持运行。
- 先执行停止阶段；停止阶段失败则不进入启动阶段。

### supervisor 退出

常驻 supervisor 在以下情况结束：

- 收到 `exit`（别名 `manager-exit`）：对仍活动、失败或待重启的 unit 执行全量停止（`ExecStop=` 与 `TimeoutStopSec=` 生效，最后用 `NtTerminateProcess` 结束主进程），随后关闭管道和锁并退出。
- 管道监听失败等致命运行时错误：同样先尽力停止全部 unit，再退出。
- 初始实例锁冲突、锁文件无法创建或 unit 目录初次加载失败：记录原因后退出；此时尚未启动任何服务。
- 被外部强制结束或系统关闭：不会走上述停止事务，`ExecStop=` 不保证运行，已启动的服务进程可能残留。

停止失败会打印并记录，但不会阻止 supervisor 退出。`default.target` 不存在或启动失败、target 被停止、所有 unit 变为 inactive，都不属于退出条件。

## 6. 状态名

`status` / `list-units` 中的人读状态：

| 状态 | 含义 |
| --- | --- |
| `inactive` | 未运行；oneshot 不保持或正常停止后。 |
| `active (running)` | simple 主进程存在并通过监督。 |
| `active (exited)` | oneshot `RemainAfterExit=yes`，没有主进程。 |
| `active` | target 已激活。 |
| `activating (auto-restart)` | 等待 `RestartSec=` 后自动重启；`RestartPending: yes`。 |
| `failed` | 启动失败、非零退出或停止失败；可能同时有 pending restart（`status` 会显示 `activating (auto-restart)`）。 |
| `bad` | unit 文件加载错误，尚未运行。 |

`is-active` 输出纯状态词（`active`、`inactive`、`failed`、`activating`、`deactivating`），**只有 `active` 返回退出码 0**；`active (exited)` 的 oneshot 与 target 都算 active。

## 7. 实用例子

按顺序启动的 oneshot 并聚合到 target：

```ini
# order-b.service
[Service]
Type=oneshot
ExecStart=C:\Windows\ntvsd\bin\job.exe --name B --exit-after 20
```

```ini
# order-a.service
[Unit]
After=order-b.service
[Service]
Type=oneshot
ExecStart=C:\Windows\ntvsd\bin\job.exe --name A --exit-after 20
```

```ini
# order.target
[Unit]
Wants=order-a.service order-b.service
After=order-a.service order-b.service
```

`start order.target` 会依次等待 B、A 完成，再激活 target。

共享成员：

```ini
# group-one.target
[Unit]
Wants=svc-one.service svc-two.service svc-shared.service
After=svc-one.service svc-two.service svc-shared.service
```

```ini
# group-two.target
[Unit]
Wants=svc-shared.service
After=svc-shared.service
```

两个 target 都启动后执行 `stop group-one.target`：`group-one.target`、`svc-one.service`、`svc-two.service` 停止；`svc-shared.service` 与 `group-two.target` 保留。

完整可运行夹具见 [tests/units/](../tests/units/)。

`default.target` 与常驻服务的常用示例（服务可执行文件需自行提供）：

```ini
# default.target
[Unit]
Description=Native boot target
Wants=hello.service
After=hello.service
```

```ini
# hello.service
[Unit]
Description=Long-running Native service

[Service]
Type=simple
Restart=on-failure
RestartSec=2s
ExecStart=C:\Windows\ntvsd\bin\hello-native.exe
```
