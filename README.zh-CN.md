# rawbash

<p>
  <a href="https://www.npmjs.com/package/@rawbash/cli"><img src="https://img.shields.io/npm/v/@rawbash/cli?label=npm" alt="npm" height="20"></a>
  <a href="https://github.com/Haruhiyuki/rawbash/actions/workflows/ci.yml"><img src="https://github.com/Haruhiyuki/rawbash/actions/workflows/ci.yml/badge.svg" alt="CI" height="20"></a>
  <a href="https://github.com/Haruhiyuki/rawbash/blob/main/LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue.svg" alt="License: MIT" height="20"></a>
</p>

[English](https://github.com/Haruhiyuki/rawbash/blob/main/README.md) | 简体中文

一个用 C11 从零写成的 Windows 版 Bash 5.2 兼容 Shell。它直接运行在 Win32 之上，不依赖 WSL、Cygwin 或 MSYS2，主程序只有一个约 354 KB 的可执行文件。

另有一个可选的 `bwtools.exe`，把 `ls`、`grep`、`find`、`awk`、`sed`、`diff`、`sha256sum`、`timeout` 等 36 个常用 Unix 命令打包成一个约 289 KB 的程序。

```powershell
'find src -name "*.ts" | xargs grep -n TODO' | rawbash -euo pipefail -s
```

## 安装

```powershell
# 已安装 Node.js 18+（会同时安装 MCP Server 和升级命令）
npx @rawbash/cli install

# 未安装 Node.js
irm https://raw.githubusercontent.com/Haruhiyuki/rawbash/main/scripts/install.ps1 | iex
```

两种方式都会把文件装到 `%LOCALAPPDATA%\rawbash`，将其加入用户 `PATH`，并为 AI 编程助手装好 Skill（见下文）。装完后打开一个新终端，输入 `rawbash` 即可使用。

升级、检查和卸载：

```powershell
npx @rawbash/cli upgrade     # 原地升级，也可以直接运行 rawbash-upgrade
npx @rawbash/cli doctor      # 检查安装是否完整、有没有新版本
npx @rawbash/cli uninstall   # 卸载，并清理 PATH
```

如果不想安装，也可以从 [Releases](https://github.com/Haruhiyuki/rawbash/releases) 下载压缩包，解压到任意目录后直接运行 `bash.exe`。

> **为什么命令叫 `rawbash` 而不是 `bash`？** Windows 自带的 `System32\bash.exe` 是 WSL 的启动器，而且在 `PATH` 中排得更靠前。为了兼容按 `bash` 这个名字调用的脚本，安装程序也会在 `rawbash.exe` 旁边放一份 `bash.exe`。

## 为什么做 rawbash

在 Windows 上用 Bash，通常要么装一套模拟 POSIX 的环境（Git Bash、MSYS2、Cygwin），要么跑一个 Linux 虚拟机（WSL）。rawbash 走的是另一条路：用的是 Bash 语法，打交道的却是普通的 Windows 进程、路径和文件。

- **参数原样传递。** `/F`、`/c`、`/api/v1` 写什么就传什么，没有 `/c/Users/...` 这种需要来回转换的挂载路径。
- **Windows 命令和 POSIX 脚本都能直接跑。** `npm`、`npx` 等命令会正确找到对应的 `.cmd` 或 `.exe`；以 `#!/bin/sh`、`#!/bin/bash`、`#!/usr/bin/env node` 开头的脚本也能直接执行，不会被转给 WSL。
- **不留孤儿进程。** 默认情况下，Shell 启动的所有进程都在同一个 Job Object 里，Shell 退出或命令超时时，整棵进程树会一起结束。
- **UTF-8 和二进制数据不会被改坏。** 管道和重定向直接使用原生句柄，不经过代码页转换，也不受 CRT 文本模式影响。
- **小、快、无额外依赖。** 两个程序只依赖系统自带的 DLL（`KERNEL32`、`ADVAPI32` 和 UCRT），启动只需 7 毫秒左右（见[实测数据](#实测数据)）。

rawbash 最初是为 AI 编程助手和自动化脚本设计的，平时当交互式 Shell 用也很顺手。

## 给 AI 编程助手用

在 Windows 上，编程助手一般只能用 PowerShell，而按 Bash 习惯写的命令在这里常常出了错却不报错：带嵌套引号的参数传给外部程序时会被拆乱；`npm test -- --grep x` 里的 `--` 会被吞掉，因为 PowerShell 实际调用的是 `npm.ps1`。有了 rawbash，Agent 就能直接用它最熟悉的 Bash。

接入方式有三种：

| 方式 | 适用场景 | 如何配置 |
|---|---|---|
| MCP Server | 任何支持 MCP 的客户端。无需 Skill，命令完全不经过 PowerShell | 在 MCP 配置中添加 `rawbash-mcp`（见下文） |
| Skill | 支持 Skill 的 Agent，如 Codex、Claude Code、Cursor、Gemini | 安装时自动配置 |
| Node.js SDK | 自己开发的 Agent、IDE 插件或 Electron 应用 | `npm install @rawbash/cli` |

### MCP Server

`@rawbash/cli` 自带一个零依赖的 stdio MCP Server，只提供一个 `bash` 工具。它由客户端按需启动，不需要常驻后台。

```json
{
  "mcpServers": {
    "rawbash": {
      "command": "rawbash-mcp",
      "args": []
    }
  }
}
```

如果客户端尚未重载用户 `PATH`，可直接把 `"command"` 填为 `%LOCALAPPDATA%\rawbash\bin\rawbash-mcp.cmd` 的绝对路径。MCP `bash` 工具用于同步执行并在退出或超时时清理进程树；需要跨命令存活的 GUI 或常驻服务请在外层使用 `rawbash --launch`。

如果没有事先安装，可以改用 `npx` 启动：

```json
{
  "mcpServers": {
    "rawbash": {
      "command": "npx",
      "args": ["-y", "@rawbash/cli", "mcp"]
    }
  }
}
```

### Skill

安装程序会把一份简短的 `SKILL.md` 写入 `~/.agents/skills/rawbash/`；如果本机有 `.claude`、`.codex`、`.cursor` 或 `.gemini` 目录，也会各写一份。Agent 读过它，就知道本机装有 rawbash、怎样从 PowerShell 调用它，以及它和 Git Bash 有哪些不同。

### Node.js SDK

```ts
import { exec } from '@rawbash/cli';

const res = await exec('find src -name "*.ts" | sort', {
  cwd: 'C:\\Projects\\my-app',
  timeoutMs: 30_000,
});
```

`exec()` 默认只把白名单里的环境变量传给子进程，宿主机上的 API Key 不会泄漏给 Agent 执行的命令。它还支持流式输出、用 `AbortSignal` 取消、限制输出大小，超时后会结束整棵进程树。完整 API（含 Electron 打包说明）见 [docs/embedding.md](https://github.com/Haruhiyuki/rawbash/blob/main/docs/embedding.md)。

### `--tools-first` 是什么

安装器仍把 `tools` 追加到 Windows 用户 `PATH` 末尾。rawbash、SDK 和 MCP 默认采用 `before-system32`，在进程内把工具目录放到 `System32` 前面，让 POSIX 版 `find`、`sort`、`timeout` 优先于 Windows 同名程序，同时保留更靠前的目录顺序。`--tools-first` 仍可作为显式选择默认模式的兼容别名。用 `rawbash --tools=off -c 'type -P find'` 保留继承的顺序，或设置 `RAWBASH_TOOLS_PRECEDENCE=off` 关闭原生 rawbash 和 MCP 的自动调整。

## 让 Windows 应用在命令结束后继续运行

需要跨命令运行的 GUI 或常驻服务，请从 PowerShell 直接调用 `rawbash --launch [--cwd DIR] [--log FILE] -- PROGRAM [ARG ...]`。例如 `rawbash --launch -- notepad.exe "笔记.txt"` 会打印 PID 并立即返回。标准输入接到 NUL，输出默认丢弃，指定日志后追加写入。请自行安排停止服务。

普通 Shell、SDK 和 MCP 仍会清理进程树。`&`、`nohup` 和重定向都无法绕过清理；嵌套调用 `--launch` 仍受外层 Job 管辖。

## 实测数据

以下数据在 Windows 11（`NT 10.0.26300`）上用 [`benchmarks/bench.ps1`](https://github.com/Haruhiyuki/rawbash/blob/main/benchmarks/bench.ps1) 测得，每项运行 30 次：

| Shell | 冷启动（`true`，中位数） | 200 行管道（`wc -l`，中位数） | 体积 |
|---|---:|---:|---:|
| **rawbash** | **6.87 ms** | **23.72 ms** | **354 KB**（另加 289 KB 的 `bwtools`） |
| Git Bash (MSYS2) | 41.55 ms（慢 6.0 倍） | 76.29 ms（慢 3.2 倍） | 安装后 300 MB 以上 |
| Windows PowerShell 5.1 | 173.05 ms（慢 25.2 倍） | 231.65 ms（慢 9.8 倍） | 系统自带 |

我们还让 Codex CLI 在四种配置下完成同一个多步骤工程任务：修复 4 个 Bug，在含中文和空格的路径中迁移一个配置项，汇总日志，最后通过 lint、测试和校验脚本。四次都顺利完成：

| Agent 配置 | 工具调用次数（失败次数） | 耗时 | 输入 Token | 输出 Token |
|---|---:|---:|---:|---:|
| rawbash + Skill | 5（0） | 80 秒 | 16.3 万 | 2.1 千 |
| rawbash MCP，无 Skill | 5（0） | 79 秒 | 18.4 万 | 2.7 千 |
| 只用 PowerShell | 6（1） | 117 秒 | 21.0 万 | 3.7 千 |
| 只把 rawbash 加入 `PATH`，无 Skill 和 MCP | 12（2） | 109 秒 | 35.0 万 | 2.7 千 |

每种配置只跑了一次，数字仅供参考。如果任务很短（只有一两条命令），单用 PowerShell 反而更省，因为不用先读 Skill。测试环境、任务细节和局限说明见 [docs/agent-benchmark.md](https://github.com/Haruhiyuki/rawbash/blob/main/docs/agent-benchmark.md)（英文）。

## 功能

- **语法：** 管道（`|` 与 `|&`）及 `PIPESTATUS`、`pipefail`，复合命令，函数，索引数组与关联数组，参数展开，算术运算，花括号展开，通配（`globstar`、`nullglob`、`dotglob`、`nocaseglob`），`[[ ... =~ ... ]]`，here-doc，`trap`、`set`、`shopt`。
- **进程替换：** `<(cmd)` 和 `>(cmd)`，底层是只有当前用户能访问的命名管道。
- **作业控制：** `&`、`jobs`、`wait`、`kill`。
- **交互体验：** Emacs 风格的行编辑；跨会话保存的历史记录（`$HISTFILE`、`↑`/`↓`、`Ctrl+R`）；Tab 补全，遇到含空格的路径会自动加引号；在 Windows Terminal 中同步当前目录（`OSC 9;9`）；中文和 emoji 的光标移动准确；命令输错时给出拼写建议。
- **44 个内建命令**（含 `mapfile`/`readarray`、`getopts`、`pushd`/`popd`/`dirs`、`read -t`、`printf '%q'`）和 **36 个工具**（含 `awk`、`timeout`、`date`、`stat`、`base64`、`sha256sum`、`which`、`ln`），都支持 `--help`。

内建命令、工具、选项和快捷键的完整列表见 [docs/reference.md](https://github.com/Haruhiyuki/rawbash/blob/main/docs/reference.md)。

## 与 Linux 上的 Bash 和 Git Bash 的区别

Windows 和 POSIX 行为不一致的地方，rawbash 以 Windows 为准。

### 路径与环境

- 没有 `/c/...` 这样的挂载路径。请用相对路径，或写成 `C:/Users/me` 这样的原生路径（用正斜杠可以省去反斜杠转义）。
- `/tmp` 没有特殊含义，指的就是当前盘符下的 `\tmp` 目录。临时文件请用 `mktemp` 创建，或放在 `"$TMPDIR"` 下（rawbash 会根据 `TEMP` 自动设置它）。
- 重定向可以使用 `/dev/null`、`/dev/stdin`、`/dev/stdout`、`/dev/stderr` 和 `/dev/fd/N`，但把这些路径当作普通文件参数传给命令（如 `cat /dev/null`）是不行的。
- `PATH` 的分隔符是 `;` 而不是 `:`，例如 `export PATH="$PWD/bin${PATH:+;$PATH}"`。

### 进程

- 不支持 `Ctrl+Z`、`fg`、`bg`，因为 Windows 没有挂起终端作业的机制。
- 后台进程会随 Shell 退出而结束。
- 3 号及以上的文件描述符只能在 Shell 内部使用（如 `exec 3>file`），不会传给外部程序。
- `<(cmd)` 只在使用它的那条命令执行期间有效。
- 传给 `.bat`、`.cmd` 的参数不能包含 `%`、`^`、`&`、`|` 等会被 `cmd.exe` 再次解释的字符。

### 换行符

- Windows 程序的输出通常以 `\r\n` 换行。用 `$(...)` 或 `read` 读取时，可以先执行 `shopt -s igncr` 去掉多余的 `\r`。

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

在 macOS 和 Linux 上，Shell 引擎和工具使用 POSIX 后端运行，所以大部分代码可以在这两个平台上开发，并用 sanitizer 检查。Windows 特有的行为由 `tests/win32` 和 CI 覆盖。

如果 `PATH` 中有 GNU Bash 5，测试还会运行 88 个以上的差分用例，逐条对比 rawbash 和真正的 Bash 的输出。macOS 自带的是 Bash 3.2，需要先执行 `brew install bash`。

想了解内部实现，请看 [docs/design.md](https://github.com/Haruhiyuki/rawbash/blob/main/docs/design.md)。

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
