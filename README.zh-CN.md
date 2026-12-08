# rawbash

[English](README.md) | 简体中文

一个用 C11 从零写成的 Windows 版 Bash 5.2 兼容 Shell。它直接运行在 Win32 之上，不需要 WSL、Cygwin 或 MSYS2，整个程序只有一个约 346 KB 的可执行文件。

另附一个可选的 `bwtools.exe`，把 `ls`、`grep`、`find`、`awk`、`sed`、`diff`、`sha256sum`、`timeout` 等 36 个常用 Unix 命令打包进一个约 289 KB 的程序里。

```powershell
rawbash -euo pipefail -c 'find src -name "*.c" | xargs grep -n main'
```

## 为什么做 rawbash

在 Windows 上用 Bash，通常要么装一套 POSIX 模拟环境（Git Bash、MSYS2、Cygwin），要么跑一个 Linux 虚拟机（WSL）。rawbash 换了个思路：语法是 Bash，操作的却是普通的 Windows 进程、路径和文件。

- **路径原样传递。** `/F`、`/c`、`/api/v1` 会按你写的样子交给程序，没有 `/c/Users/...` 这类虚拟挂载；Shell 重定向支持 `/dev/null`、`/dev/stdin`、`/dev/stdout`、`/dev/stderr` 和 `/dev/fd/N`。临时文件建议用 `mktemp` 或 `"${TMPDIR:?}"`，拼接 `PATH` 使用分号（`export PATH="$PWD/bin${PATH:+;$PATH}"`）。
- **不留孤儿进程。** Shell 启动的所有进程都放在同一个 Job Object 里，退出 Shell 或取消命令时，整棵进程树会一起结束。
- **UTF-8 与二进制安全。** 管道和重定向直接使用原生句柄，输出不会被代码页或 CRT 文本模式改动。
- **小巧、独立。** 两个程序都只依赖系统 DLL（`KERNEL32`、`ADVAPI32` 和 UCRT）。

它最初是为 AI 编程助手和自动化脚本设计的，日常当交互式 Shell 用也同样顺手。

## 安装

```powershell
# 使用 WinGet（安装 rawbash 与 bwtools）
winget install rawbash

# 或使用 npm（同时展开 36 个独立工具、rawbash-mcp、rawbash-upgrade 与 Agent Skill）
npx @rawbash/cli install
```

没有 Node.js 或 WinGet 的话：

```powershell
irm https://raw.githubusercontent.com/Haruhiyuki/rawbash/main/scripts/install.ps1 | iex
```

安装程序会把所有文件放到 `%LOCALAPPDATA%\rawbash`，加入用户 `PATH`，并配置好 Agent Skill（见下文）。重新打开终端，输入 `rawbash` 即可。

工具包默认追加在 `PATH` 末尾，所以你已经装好的 `git`、`rg`、GNU coreutils 等仍然优先。需要让 POSIX 版 `find`/`sort`/`timeout` 压过 Windows `System32` 同名命令时，加 `--tools-first` 参数（或设 `RAWBASH_TOOLS_PRECEDENCE=before-system32`）即可。

```powershell
npx @rawbash/cli upgrade     # 原地升级（也可直接运行 `rawbash-upgrade` 或 `winget upgrade rawbash`）
npx @rawbash/cli doctor      # 检查安装状态与新版本
npx @rawbash/cli uninstall   # 卸载，并清理 PATH
```

交互终端启动时会读取本地缓存给出新版本提示（`bash.exe` 自身零网络请求、不影响启动速度；设置 `RAWBASH_NO_UPDATE_CHECK=1` 可关闭提示）。

不想安装的话，也可以从 [Releases](https://github.com/Haruhiyuki/rawbash/releases) 下载压缩包，解压后直接运行 `bash.exe`。

> **为什么命令叫 `rawbash` 而不是 `bash`？** Windows 自带一个 `System32\bash.exe`（WSL 启动器），它在 `PATH` 里排得更靠前。安装程序也会在 `rawbash.exe` 旁边放一个 `bash.exe`，方便那些按这个名字调用的脚本。

### 给 AI 编程助手用

安装程序会把一份简短的 `SKILL.md` 写到 `~/.agents/skills/rawbash/`，如果本机有 `.claude`、`.codex`、`.cursor` 或 `.gemini` 目录也会一并写入。它告诉 Agent 本机装了 rawbash，以及它和 Git Bash 的主要区别：路径是原生的，后台进程会随 Shell 一起结束。

`@rawbash/cli` 还内置了一个零第三方依赖的 stdio MCP Server，只暴露一个干净的 `bash` 工具（完全绕开 PowerShell 5.1 的引号与编码问题，按需启动、不常驻后台）。安装后直接把 MCP 客户端指向 `rawbash-mcp` 即可：

```json
{
  "mcpServers": {
    "rawbash": {
      "command": "rawbash-mcp"
    }
  }
}
```

（未提前安装也可以直接用 `"command": "npx", "args": ["-y", "@rawbash/cli", "mcp"]`。）

如果要在自己的 Agent 或 Electron 应用里嵌入 rawbash（详见 [docs/embedding.md](docs/embedding.md)）：

```ts
import { exec } from '@rawbash/cli';

const res = await exec('find src -name "*.ts" | sort', {
  cwd: 'C:\\Projects\\my-app',
  toolsPrecedence: 'before-system32',
  timeoutMs: 30_000,
});
```

`exec()` 默认开启环境变量白名单隔离（防止宿主 API Key 泄漏）、原子化 SDK 工具缓存、流式输出回调、`AbortSignal` 取消与 Electron `app.asar.unpacked` 路径解析；同时也导出底层 `bashPath` 与 `createShellEnv()`。

## Windows 11 实测基准

在 Windows 11（`NT 10.0.26300`）上运行 [`benchmarks/bench.ps1`](benchmarks/bench.ps1)（每项 30 轮）：

| Shell | 冷启动（`true`，中位数） | 200 行管道（`wc -l`，中位数） | 体积 |
|---|---:|---:|---:|
| **rawbash** | **6.87 ms** | **23.72 ms** | **346 KB**（+ 289 KB `bwtools`） |
| Git Bash (MSYS2) | 41.55 ms（慢 6.0 倍） | 76.29 ms（慢 3.2 倍） | 约 300+ MB 安装 |
| Windows PowerShell 5.1 | 173.05 ms（慢 25.2 倍） | 231.65 ms（慢 9.8 倍） | 系统自带 |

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
