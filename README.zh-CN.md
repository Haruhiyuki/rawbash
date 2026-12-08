# rawbash

[![npm](https://img.shields.io/npm/v/@rawbash/cli?label=npm)](https://www.npmjs.com/package/@rawbash/cli)
[![CI](https://github.com/Haruhiyuki/rawbash/actions/workflows/ci.yml/badge.svg)](https://github.com/Haruhiyuki/rawbash/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](https://github.com/Haruhiyuki/rawbash/blob/main/LICENSE)

[English](https://github.com/Haruhiyuki/rawbash/blob/main/README.md) | 简体中文

一个用 C11 从零写成的 Windows 版 Bash 5.2 兼容 Shell。它直接运行在 Win32 之上，不需要 WSL、Cygwin 或 MSYS2，整个程序只有一个约 354 KB 的可执行文件。

另附一个可选的 `bwtools.exe`，把 `ls`、`grep`、`find`、`awk`、`sed`、`diff`、`sha256sum`、`timeout` 等 36 个常用 Unix 命令打包进一个约 289 KB 的程序里。

```powershell
rawbash --tools-first -euo pipefail -c 'find src -name "*.ts" | xargs grep -n TODO'
```

## 安装

```powershell
# 有 Node.js 18+（会一并安装 MCP Server 和升级工具）
npx @rawbash/cli install

# 没有 Node.js
irm https://raw.githubusercontent.com/Haruhiyuki/rawbash/main/scripts/install.ps1 | iex
```

两种方式都会安装到 `%LOCALAPPDATA%\rawbash`，加入用户 `PATH`，并配置 Agent Skill（见[给 AI 编程助手用](#给-ai-编程助手用)）。重新打开终端，输入 `rawbash` 即可。

```powershell
npx @rawbash/cli upgrade     # 或直接运行 rawbash-upgrade
npx @rawbash/cli doctor      # 检查安装状态与新版本
npx @rawbash/cli uninstall   # 完整卸载，并清理 PATH
```

不想安装的话，可以从 [Releases](https://github.com/Haruhiyuki/rawbash/releases) 下载压缩包，解压到任意位置后直接运行 `bash.exe`。

> **为什么命令叫 `rawbash` 而不是 `bash`？** Windows 自带一个 `System32\bash.exe`（WSL 启动器），它在 `PATH` 里排得更靠前。安装程序也会在 `rawbash.exe` 旁边放一个 `bash.exe`，方便那些按这个名字调用的脚本。

## 为什么做 rawbash

在 Windows 上用 Bash，通常要么装一套 POSIX 模拟环境（Git Bash、MSYS2、Cygwin），要么跑一个 Linux 虚拟机（WSL）。rawbash 换了个思路：语法是 Bash，操作的却是普通的 Windows 进程、路径和文件。

- **参数原样传递。** `/F`、`/c`、`/api/v1` 会按你写的样子交给程序，没有 `/c/Users/...` 这类需要来回转换的虚拟挂载。
- **Windows 工具和 POSIX 脚本都能直接用。** `npm`、`npx` 等命令会找到对应的 `.cmd`/`.exe`；以 `#!/bin/sh`、`#!/bin/bash` 或 `#!/usr/bin/env node` 开头的脚本可以直接运行，不会误入 WSL。
- **不留孤儿进程。** Shell 启动的所有进程都放在同一个 Job Object 里，退出 Shell 或命令超时时，整棵进程树会一起结束。
- **UTF-8 与二进制安全。** 管道和重定向直接使用原生句柄，输出不会被代码页或 CRT 文本模式改动。
- **小巧、快速、独立。** 两个程序都只依赖系统 DLL（`KERNEL32`、`ADVAPI32` 和 UCRT），启动约 7 ms（见[实测基准](#实测基准)）。

它最初是为 AI 编程助手和自动化脚本设计的，日常当交互式 Shell 用也同样顺手。

## 给 AI 编程助手用

在 Windows 上，编程助手通常只能退回 PowerShell，而 Bash 的习惯写法在那里会悄悄出错：嵌套引号传给原生程序时会被打乱；`npm test -- --grep x` 里的 `--` 会丢失，因为 `npm` 被解析成了 `npm.ps1`。rawbash 让 Agent 用回它们熟悉的 Shell，有三种接入方式：

| 方式 | 适合 | 配置 |
|---|---|---|
| **MCP Server** | 任意 MCP 客户端；不需要 Skill，完全不经过 PowerShell 引号处理 | 在 MCP 配置里加上 `rawbash-mcp`（见下） |
| **Agent Skill** | 支持 Skill 的 Agent（Codex、Claude Code、Cursor、Gemini） | 安装程序自动完成 |
| **Node.js SDK** | 自研 Agent、IDE 插件或 Electron 应用 | `npm install @rawbash/cli` |

**MCP Server。** `@rawbash/cli` 内置一个零依赖的 stdio MCP Server，只提供一个 `bash` 工具，按需启动，不常驻后台：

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

没有提前安装的话，可以用 `"command": "npx", "args": ["-y", "@rawbash/cli", "mcp", "--tools-first"]`。

**Agent Skill。** 安装程序会把一份简短的 `SKILL.md` 写到 `~/.agents/skills/rawbash/`，如果本机有 `.claude`、`.codex`、`.cursor` 或 `.gemini` 目录也会一并写入。它告诉 Agent 本机装了 rawbash、如何从 PowerShell 调用，以及它和 Git Bash 的区别。

**Node.js SDK。** 完整 API（包括 Electron 打包）见 [docs/embedding.md](https://github.com/Haruhiyuki/rawbash/blob/main/docs/embedding.md)。

```ts
import { exec } from '@rawbash/cli';

const res = await exec('find src -name "*.ts" | sort', {
  cwd: 'C:\\Projects\\my-app',
  toolsPrecedence: 'before-system32',
  timeoutMs: 30_000,
});
```

`exec()` 默认只传递白名单内的环境变量，宿主机上的 API Key 不会泄漏给 Agent 执行的命令。它还支持流式输出回调、`AbortSignal` 取消和输出大小上限，超时时会清理整棵进程树。

### 关于 `--tools-first`

36 个工具默认追加在 `PATH` **末尾**，所以你已经装好的 `git`、`rg`、GNU coreutils 等仍然优先。代价是 Windows `System32` 里自带的 `find.exe`、`sort.exe`、`timeout.exe` 也会优先。加上 `--tools-first`（或设置 `RAWBASH_TOOLS_PRECEDENCE=before-system32`），工具会被移到 `System32` 之前，而你自己的工具仍然排在最前面。上面的示例都带了这个参数，因为 Agent 几乎总是需要 POSIX 版本。

## 实测基准

在 Windows 11（`NT 10.0.26300`）上运行 [`benchmarks/bench.ps1`](https://github.com/Haruhiyuki/rawbash/blob/main/benchmarks/bench.ps1)，每项 30 轮：

| Shell | 冷启动（`true`，中位数） | 200 行管道（`wc -l`，中位数） | 体积 |
|---|---:|---:|---:|
| **rawbash** | **6.87 ms** | **23.72 ms** | **354 KB**（+ 289 KB `bwtools`） |
| Git Bash (MSYS2) | 41.55 ms（慢 6.0 倍） | 76.29 ms（慢 3.2 倍） | 约 300+ MB 安装 |
| Windows PowerShell 5.1 | 173.05 ms（慢 25.2 倍） | 231.65 ms（慢 9.8 倍） | 系统自带 |

我们还让 Codex CLI 在不同配置下完成同一个多步工程任务（修复 4 个 Bug、在含中文和空格的路径间迁移配置项、汇总日志，并通过 lint、测试和校验脚本）。四次运行都完成了任务：

| Agent 配置 | 工具调用（失败） | 耗时 | 输入 Token | 输出 Token |
|---|---:|---:|---:|---:|
| rawbash + Skill | 5（0） | 80 s | 163 K | 2.1 K |
| rawbash MCP，无 Skill | 5（0） | 79 s | 184 K | 2.7 K |
| 仅 PowerShell | 6（1） | 117 s | 210 K | 3.7 K |
| rawbash 在 `PATH` 中，无 Skill 也无 MCP | 12（2） | 109 s | 350 K | 2.7 K |

以上每种配置只跑了一次，数据仅供参考。对于很短的任务（一两条命令），只用 PowerShell 反而更省，因为不需要先读 Skill。测试环境、任务细节和注意事项见 [docs/agent-benchmark.md](https://github.com/Haruhiyuki/rawbash/blob/main/docs/agent-benchmark.md)（英文）。

## 功能

- **语言：** 管道（`|` 与 `|&`）及 `PIPESTATUS`、`pipefail`，复合命令，函数，索引数组与关联数组，参数展开，算术运算，花括号展开，通配（`globstar`、`nullglob`、`dotglob`、`nocaseglob`），`[[ ... =~ ... ]]`，here-doc，`trap`、`set`、`shopt`。
- **进程替换：** `<(cmd)` 和 `>(cmd)`，基于仅当前用户可访问的命名管道。
- **作业控制：** `&`、`jobs`、`wait`、`kill`。
- **交互体验：** Emacs 风格行编辑、跨会话历史（`$HISTFILE`、`↑`/`↓`、`Ctrl+R`）、给含空格路径自动加引号的 Tab 补全、Windows Terminal `OSC 9;9` 当前目录同步、中文和 emoji 的正确光标定位，以及输错命令时的拼写提示。
- **44 个内建命令**（含 `mapfile`/`readarray`、`getopts`、`pushd`/`popd`/`dirs`、`read -t`、`printf '%q'`）和 **36 个工具**（含 `awk`、`timeout`、`date`、`stat`、`base64`、`sha256sum`、`which`、`ln`），都支持 `--help`。

完整的内建命令、工具、选项和快捷键列表见 [docs/reference.md](https://github.com/Haruhiyuki/rawbash/blob/main/docs/reference.md)。

## 和 Linux 上的 Bash、Git Bash 有什么不同

当 Windows 和 POSIX 的行为不一致时，rawbash 遵循 Windows。

**路径与环境**

- 没有 `/c/...` 挂载路径。请使用相对路径，或 `C:/Users/me` 这样的原生路径（用正斜杠可以避免反斜杠转义）。
- `/tmp` 没有特殊含义，它只是当前盘符下的 `\tmp`。请用 `mktemp` 或 `"$TMPDIR"`（rawbash 会根据 `TEMP` 自动设置）。
- 重定向支持 `/dev/null`、`/dev/stdin`、`/dev/stdout`、`/dev/stderr` 和 `/dev/fd/N`；把这些路径当普通文件参数传给命令（如 `cat /dev/null`）则不行。
- `PATH` 用 `;` 分隔，而不是 `:`，例如 `export PATH="$PWD/bin${PATH:+;$PATH}"`。

**进程**

- 没有 `Ctrl+Z`、`fg`、`bg`，因为 Windows 没有终端作业挂起这一机制。
- 后台进程会在 Shell 退出时结束。
- 3 号及以上的文件描述符在 Shell 内部可用（如 `exec 3>file`），但不会传给外部程序。
- `<(cmd)` 只在使用它的那条命令执行期间有效。
- 传给 `.bat`、`.cmd` 的参数不能包含 `%`、`^`、`&`、`|` 等会被 `cmd.exe` 二次解释的字符。

**文本**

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

内部实现见 [docs/design.md](https://github.com/Haruhiyuki/rawbash/blob/main/docs/design.md)。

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

[MIT](https://github.com/Haruhiyuki/rawbash/blob/main/LICENSE)
