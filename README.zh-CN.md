# rawbash

[English](README.md) | 简体中文

一个用 C11 从零写成的 Windows 原生 Bash 5.2 兼容 Shell。它直接运行在 Win32 之上，不需要 WSL、Cygwin 或 MSYS2，整个程序只有一个约 354 KB 的可执行文件。

另附一个可选的 `bwtools.exe`，把 `ls`、`grep`、`find`、`awk`、`sed`、`diff`、`sha256sum`、`timeout` 等 36 个常用 Unix 命令打包进一个约 289 KB 的单文件里。

```powershell
rawbash --tools-first -euo pipefail -c 'find src -name "*.c" | xargs grep -n main'
```

## 为什么做 rawbash

在 Windows 上用 Bash，通常要么装一套 POSIX 模拟环境（Git Bash、MSYS2、Cygwin），要么跑一个 Linux 虚拟机（WSL）。rawbash 换了个思路：语法是 Bash，直接操作的却是普通的 Windows 进程、路径和文件。

- **零路径改写。** `/F`、`/c`、`/api/v1` 会原封不动传给程序，没有 `/c/Users/...` 这类虚拟挂载；Shell 重定向支持 `/dev/null`、`/dev/stdin`、`/dev/stdout`、`/dev/stderr` 和 `/dev/fd/N`。临时文件建议用 `mktemp` 或 `"${TMPDIR:?}"`，拼接 `PATH` 使用分号（`export PATH="$PWD/bin${PATH:+;$PATH}"`）。
- **原生兼容 Windows 工具与 POSIX 脚本。** `npm`、`npx` 等无后缀命令自动优先命中同目录 `.exe`/`.cmd` 入口；带 `#!/bin/sh`、`#!/bin/bash` 或 `#!/usr/bin/env <prog>` 的独立脚本（如 `./scripts/verify.sh`）可直接运行，不会误触发 WSL 的 `System32\bash.exe`。
- **不留孤儿进程。** Shell 启动的所有子进程都纳入同一个 Windows Job Object（`KILL_ON_JOB_CLOSE`），退出 Shell 或超时取消时，整棵进程树会被干净回收。
- **UTF-8 与二进制安全。** 管道和重定向直接使用原生 Win32 句柄，输出不会被控制台代码页或 CRT 文本模式破坏。
- **小巧、独立。** 两个程序都只依赖系统 DLL（`KERNEL32`、`ADVAPI32` 和 UCRT）。

它最初是为 AI 编程助手和自动化流水线设计的，日常当交互式 Shell 用也同样顺手。

## 安装

```powershell
# 使用 npm（安装 rawbash、36 个独立工具、rawbash-mcp、rawbash-upgrade 与 Agent Skill）
npx @rawbash/cli install

# 没有 Node.js 时直接使用 PowerShell
irm https://raw.githubusercontent.com/Haruhiyuki/rawbash/main/scripts/install.ps1 | iex
```

安装程序会把所有文件放到 `%LOCALAPPDATA%\rawbash`，加入用户 `PATH`，并配置好 Agent Skill（见下文）。重新打开终端，输入 `rawbash` 即可。

36 个工具默认追加在 `PATH` **末尾**，你已安装的 `git`、`rg`、GNU coreutils 等仍保持优先。需要让 POSIX 版 `find`/`sort`/`timeout` 压过 Windows `System32` 同名命令（同时保留用户工具靠前）时，加 `--tools-first` 参数（或设 `RAWBASH_TOOLS_PRECEDENCE=before-system32`）即可。

```powershell
npx @rawbash/cli upgrade     # 原地升级（也可直接运行 `rawbash-upgrade`）
npx @rawbash/cli doctor      # 检查安装状态与新版本
npx @rawbash/cli uninstall   # 卸载，并清理 PATH
```

交互终端启动时会读取本地缓存给出新版本提示（`bash.exe` 自身零网络请求、不影响启动速度；设置 `RAWBASH_NO_UPDATE_CHECK=1` 可关闭提示）。

不想安装的话，也可以从 [Releases](https://github.com/Haruhiyuki/rawbash/releases) 下载压缩包，解压后直接运行 `rawbash.exe` / `bash.exe`。

> **为什么命令叫 `rawbash` 而不是 `bash`？** Windows 自带一个 `System32\bash.exe`（WSL 启动器），它在 `PATH` 里排得更靠前。安装程序也会在 `rawbash.exe` 旁边放一个 `bash.exe`，方便脚本与子进程按 `bash` 名字调用。

## 给 AI 编程助手用

rawbash 提供三种接入方式，可按场景选用：

1. **CLI + Agent Skill**（*支持 Skill 的 Codex / Claude Code / Cursor / Gemini 长任务 Token 成本最低*）：安装程序会自动把简短的 `SKILL.md` 写入 `~/.agents/skills/rawbash/`（以及本机已存在的 `.claude`、`.codex`、`.cursor`、`.gemini`），说明原生路径、`--tools-first` 与 PowerShell 5.1 UTF-8 管道用法。
2. **MCP Server（`rawbash-mcp`）**（*速度最快、无需配置 Skill、彻底绕开 PowerShell 引号转义*）：零第三方依赖的 stdio MCP Server，只暴露一个 `bash` 工具，按需启动、不常驻后台：

```json
{
  "mcpServers": {
    "rawbash": {
      "command": "rawbash-mcp",
      "args": ["--tools-first"]
    }
  }
}
```

未提前安装也可以直接按需拉起：`"command": "npx", "args": ["-y", "@rawbash/cli", "mcp", "--tools-first"]`。

3. **嵌入式 Node.js SDK（`@rawbash/cli`）**（*适合自研 Agent 与 Electron 应用，详见 [docs/embedding.md](docs/embedding.md)*）：

```ts
import { exec } from '@rawbash/cli';

const res = await exec('find src -name "*.ts" | sort', {
  cwd: 'C:\\Projects\\my-app',
  toolsPrecedence: 'before-system32',
  timeoutMs: 30_000,
});
```

`exec()` 默认开启环境变量白名单隔离（防止宿主 API Key 泄漏）、原子化内容哈希 SDK 工具缓存、流式输出回调、`AbortSignal` 取消与 Electron `app.asar.unpacked` 路径解析；同时也导出底层 `bashPath` 与 `createShellEnv()`。

## Windows 11 实测基准

### 启动与管道微基准

在 Windows 11（`NT 10.0.26300`）上运行 [`benchmarks/bench.ps1`](benchmarks/bench.ps1)（每项 30 轮）：

| Shell | 冷启动（`true`，中位数） | 200 行管道（`wc -l`，中位数） | 体积 |
|---|---:|---:|---:|
| **rawbash** | **6.87 ms** | **23.72 ms** | **354 KB**（+ 289 KB `bwtools`） |
| Git Bash (MSYS2) | 41.55 ms（慢 6.0 倍） | 76.29 ms（慢 3.2 倍） | 约 300+ MB 安装 |
| Windows PowerShell 5.1 | 173.05 ms（慢 25.2 倍） | 231.65 ms（慢 9.8 倍） | 系统自带 |

### 多步 Coding Agent 实战对比

在 Windows 11 上用 Codex CLI（`0.174.0`）执行同一项 16 文件工程长任务（4 处多模块 Bug 修复 + UTF-8 无 BOM/LF lint、跨中文与空格目录配置迁移、150 行日志错误统计与 Top-3 慢请求聚合、配置 diff、严格参数 `npm test -- --filter "order pipeline" --strict` 与 `./scripts/verify.sh`）：

| 使用方式 | 步数（报错） | 总耗时 | Input Tokens（非缓存） | Output Tokens |
|---|---:|---:|---:|---:|
| **`rawbash` CLI + `SKILL.md`** | **5**（0） | 80.1 s | **163,150**（**17,230**） | **2,146** |
| **`rawbash-mcp --tools-first`（无 Skill）** | **5**（0） | **79.1 s** | 183,724（29,740） | 2,720 |
| Windows PowerShell 5.1 | 6（1） | 117.1 s | 210,279（19,943） | 3,732 |
| `rawbash` CLI（无 Skill / 无 MCP） | 12（2） | 108.6 s | 349,898（40,906） | 2,689 |

> 仅执行 1–3 步简单本地命令（无 `.sh` 脚本与 `--` 参数透传）时，原生 PowerShell 省去首轮读 Skill 的开销，输入 Token 可更少；进入多步工程任务后，`rawbash`（Skill 或 MCP 模式）快约 32%、输出 Token 减少 27–42%，并彻底避开 PowerShell 静默吞 `--` 参数和默认写 BOM/CRLF 的坑。

## 功能

- **语言：** 管道（`|` 与 `|&`）及 `PIPESTATUS`、`pipefail`，复合命令，函数，索引数组与关联数组，参数展开，算术运算，花括号展开，通配（`globstar`、`nullglob`、`dotglob`、`nocaseglob`），`[[ ... =~ ... ]]`，here-doc，`trap`、`set`、`shopt`。
- **进程替换：** `<(cmd)` 和 `>(cmd)`，基于仅当前用户可访问的命名管道。
- **作业控制：** `&`、`jobs`、`wait`、`kill`。
- **交互体验：** Emacs 风格行编辑、跨会话历史持久化（`$HISTFILE`、`↑`/`↓`、`Ctrl+R`）、含空格路径自动补引号的 Tab 补全、Windows Terminal `OSC 9;9` 当前目录同步、中文和 emoji 光标定位，以及输错命令时的拼写提示。
- **44 个内建命令**（含 `mapfile`/`readarray`、`getopts`、`pushd`/`popd`/`dirs`、`read -t`、`printf '%q'`）和 **36 个工具**（含 `awk`、`timeout`、`date`、`stat`、`base64`、`sha256sum`、`which`、`ln`），都支持 `--help`。

完整的内建命令、工具和快捷键列表见 [docs/reference.md](docs/reference.md)。

## 和 Linux 上的 Bash 有什么不同

当 Windows 和 POSIX 的行为不一致时，rawbash 遵循 Windows：

- 没有 `Ctrl+Z`、`fg`、`bg`，因为 Windows 没有终端作业挂起这一机制。
- 后台进程会在 Shell 退出时结束。
- 3 号及以上的文件描述符在 Shell 内部可用（如 `exec 3>file`），但不会传给外部程序。
- 传给 `.bat`、`.cmd` 的参数不能包含 `%`、`^`、`&`、`|` 等会被 `cmd.exe` 二次解释的字符。
- `<(cmd)` 只在使用它的那条命令执行期间有效。
- Windows 工具的输出通常以 `\r\n` 结尾。用 `$(...)` 或 `read` 读取时，可以执行 `shopt -s igncr` 去掉 `\r`。

## 构建

需要 CMake 3.20+、Ninja 和 C11 编译器（MSVC、MinGW-w64 或 Clang）。

```powershell
# Windows
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

```bash
# macOS / Linux，开启 AddressSanitizer 和 UBSan
cmake -S . -B build -G Ninja -DRAWBASH_ENABLE_ASAN=ON
cmake --build build
ctest --test-dir build --output-on-failure

# 交叉编译 Windows 版本
cmake -S . -B build-win64 -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake
cmake --build build-win64
```

在 macOS 和 Linux 上，Shell 引擎和工具包运行在 POSIX 后端上，因此大部分代码都可以在这两个平台开发并用 sanitizer 测试。Windows 特有的行为由 `tests/win32` 和 CI 覆盖。

如果 `PATH` 中有 GNU Bash 5，测试还会额外跑 88+ 个差分用例，逐一比对 rawbash 与真实 Bash 的输出。macOS 自带的是 Bash 3.2，需要先 `brew install bash`。

内部实现见 [docs/design.md](docs/design.md)。

## 目录结构

```text
src/
  base/        字符串、内存池、哈希表、UTF-8/UTF-16
  pal/         平台层：win32/ 与 host_posix/
  frontend/    词法与语法分析
  expand/      单词展开、算术、通配、正则
  runtime/     执行、变量、文件描述符、管道、作业
  builtins/    Bash 内建命令
  lineedit/    行编辑、历史、补全
tools/bwtools/ 36 个工具
packages/      npm 包（@rawbash/cli、@rawbash/win32-x64）
scripts/       PowerShell 安装脚本
skills/        Agent Skill
tests/         单元测试、差分测试与 Windows 端到端测试
```

## 许可证

[MIT](LICENSE)
