# GitHub Actions CI 与发布

工作流文件：[`.github/workflows/ci.yml`](../.github/workflows/ci.yml)。

## 1. 触发条件

| 事件 | 分支 | 行为 |
| --- | --- | --- |
| `push` | `main` | 测试、构建、打包，并发布正式 GitHub Release |
| `push` | `develop` | 测试、构建、打包，并发布 Pre-release |
| `pull_request` | 目标为 `main` / `develop` | 只测试、构建、打包；不发布 |
| `workflow_dispatch` | 任意分支 | 只测试、构建、打包；不发布 |

同一分支的 `pull_request` 运行会在新提交到来时取消旧运行。`main` / `develop` 的 push 运行不取消，避免中断正在生成的发布资产。

## 2. 构建任务（windows-2022）

`build-test` 运行在 GitHub-hosted `windows-2022` runner 上，步骤顺序：

1. 检出代码，安装 Python 3（`actions/setup-python@v5`），供 WDK 下载/解包使用。
2. 读取根目录的 `VERSION` 文件（唯一版本来源）并校验 SemVer 形式；写入 job output `version` 和 `VERSION` 环境变量。`scripts/build.ps1` 会从同一个文件生成编译期头文件。
3. 运行 `scripts/test-host.ps1`：编译并运行宿主侧 unit 解析器测试（当前 118 项检查）。
4. 恢复/保存 WDK 7.1.0 缓存：
   - 缓存路径：`C:\WinDDK\7600.16385.1`
   - 缓存 key：`wdk-7.1.0-windows-2022-v1`
   - 缓存未命中时，`scripts/ci/setup-wdk.ps1 -ToolsDir C:\WinDDK` 会下载微软官方 WDK 7.1.0 ISO（约 620 MB）、下载 LessMSI、解包 MSI 并合并头文件/库/工具树。首次 CI 会比较慢，后续运行从缓存恢复。
5. `scripts/build.ps1 -Architecture all` 构建 x64 与 x86 的 Native `ntvsd.exe`，并检查 `Subsystem=Native` 和仅导入 `ntdll.dll`；同时用 Visual Studio 的 Win32 配置构建同架构的 `ntvsdctl.exe` 控制台客户端并检查 `Subsystem=Windows`。
6. `scripts/package.ps1 -SkipBuild -Version $env:VERSION` 生成：
   - `ntvsd-<version>-x64.zip`
   - `ntvsd-<version>-x86.zip`
   - `SHA256SUMS.txt`
7. 把上述三项复制到 `release-assets/`，确认文件名齐全后上传为 workflow artifact `ntvsd-release-assets`（保留 7 天）。

runner 不预装 WDK 7.1.0，因此 `scripts/ci/setup-wdk.ps1` 和 `scripts/ci/download-wdk.py` 已纳入仓库；它们基于同作者的 `wsl-native` 工具链脚本，默认输出到 `C:\WinDDK`，与 `scripts/build.ps1` 的 WDK 搜索顺序一致。

## 3. 发布任务（ubuntu-latest）

`release` 只在下述条件运行：

```yaml
if: github.event_name == 'push' && (github.ref == 'refs/heads/main' || github.ref == 'refs/heads/develop')
```

它依赖 `build-test` 成功，下载 `ntvsd-release-assets` 后调用 `softprops/action-gh-release@v2`。发布资产包括：

- `ntvsd-<version>-x64.zip`
- `ntvsd-<version>-x86.zip`
- `SHA256SUMS.txt`

自动生成 release notes（GitHub 的 `generate_release_notes`），并在正文前附加版本/commit 信息。

### 标签与版本规则

| 分支 | 标签 | `prerelease` | `make_latest` |
| --- | --- | --- | --- |
| `main` | `v<version>` | `false` | `true` |
| `main`（`v<version>` 标签已存在于其他 commit） | `v<version>+build.<run_number>` | `false` | `true` |
| `develop` | `v<version>-pre.<run_number>` | `true` | `false` |

`<version>` 来自根目录的 `VERSION` 文件，因此**发布新正式版本前先修改该文件**。例如将 `0.2.0` 改为 `0.3.0` 后推送/合并到 `main`，会创建 `v0.3.0`。

- 如果 `main` 前进但版本号没变，`v<version>` 标签已经指向旧 commit；工作流改用带 SemVer build metadata 的唯一标签 `v<version>+build.<run_number>`，避免移动已发布的标签。
- 同一 commit 重跑工作流时，`v<version>` 指向该 commit，继续使用同一个干净标签并更新其 Release 资产。
- `develop` 每次 push 使用递增的 `GITHUB_RUN_NUMBER`，不会覆盖历史 Pre-release。
- `workflow_dispatch` 和 PR 不会创建 GitHub Release；需要正式发布请把改动推到 `main`，需要预发布请推到 `develop`。

## 4. 权限与仓库设置

工作流顶层为只读（`contents: read`），只有 `release` job 请求 `contents: write`。`GITHUB_TOKEN` 只需要：

- 读取仓库内容（checkout、artifact、cache 由 actions 处理）；
- 在 `release` job 中创建/更新 Release 和 tag。

如果仓库或组织在 **Settings → Actions → General → Workflow permissions** 中禁止工作流获得写权限，Release 步骤会失败；请改为允许（或由组织策略放行）`contents: write`。工作流不使用任何自定义 secret。

Action 版本：

- `actions/checkout@v7`
- `actions/setup-python@v5`
- `actions/cache@v6`
- `actions/upload-artifact@v7`
- `actions/download-artifact@v7`
- `softprops/action-gh-release@v2`

本仓库使用 Git SHA-256 对象格式。`actions/checkout@v4` 等旧版本不支持 SHA-256 仓库，因此检出、artifact 下载/上传改用支持 SHA-256 的 v7。`actions/cache` 当前没有 v7 发布，使用最新主版本 v6。

## 5. 本地验证

提交前可运行：

```powershell
pwsh scripts\test-host.ps1
pwsh scripts\build.ps1 -Architecture all
pwsh scripts\package.ps1 -SkipBuild
```

`scripts/package.ps1` 会生成 `dist\SHA256SUMS.txt`；CI 的 `release-assets/` 使用相同输出。

工作流 YAML 已用 actionlint v1.7.12 检查通过：

```powershell
actionlint .github\workflows\ci.yml
```

本地还实际执行过以下验证：

- `scripts\ci\setup-wdk.ps1 -ToolsDir <临时目录> -Force`：从微软下载 649,877,504 字节 WDK ISO，下载 LessMSI，解包 12 个 MSI 包并合并出完整 WDK 树，成功结束；
- 用该临时 WDK 作为 `WDK_ROOT` 重新执行 `scripts\build.ps1 -Architecture all`，x86/x64 均成功，且保持 `Subsystem=Native`、仅导入 `ntdll.dll`；
- 重新执行 `scripts\package.ps1 -SkipBuild`，生成的 `SHA256SUMS.txt` 与两个 zip 的实际 SHA-256 校验一致。

这些检查尚未替代真正在 GitHub-hosted runner 上的一次运行；首次运行仍可能受 runner 网络速度、缓存首次写入和仓库 Actions 权限设置影响。

`scripts/ci/setup-wdk.ps1` 在已有 `C:\WinDDK\7600.16385.1` 的机器上会立即跳过；CI 首次运行会执行完整的 ISO 下载与 LessMSI 解包。不要在需要管理员审批的受限环境里启用该步骤；GitHub-hosted runner 默认具备写入 `C:\WinDDK` 的权限。

## 6. 相关文件

- [`.github/workflows/ci.yml`](../.github/workflows/ci.yml)
- [`scripts/ci/setup-wdk.ps1`](../scripts/ci/setup-wdk.ps1)
- [`scripts/ci/download-wdk.py`](../scripts/ci/download-wdk.py)
- [`scripts/package.ps1`](../scripts/package.ps1)
- [`scripts/build.ps1`](../scripts/build.ps1)
- [`scripts/test-host.ps1`](../scripts/test-host.ps1)
