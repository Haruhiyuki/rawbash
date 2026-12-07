# rawbash

[English](README.md) | 简体中文

用纯 C11 从零实现的 Windows 原生 GNU Bash 5.2 兼容 Shell，附带一个完全解耦的可选基础命令包（`bwtools.exe`）。

不依赖 WSL、Cygwin 或 MSYS2 运行时，不引入第三方 DLL。剥离符号后的 x86_64 可执行文件仅依赖 Windows 系统库（`KERNEL32.dll`、`ADVAPI32.dll` 与系统 UCRT）。

| 产物 | 体积（x86_64, stripped） | 说明 |
|---|---|---|
| `bash.exe`（`rawbash.exe`） | ~322 KB | GNU Bash 5.2 兼容 Shell，含 38 个内建命令与交互行编辑器 |
| `bwtools.exe` | ~217 KB | 可选单文件多调用工具包，基于原生 Win32 API 实现 28 个常用 POSIX 风格命令（零 POSIX 兼容层） |

## 设计出发点

在 Windows 上执行 Bash 命令，通常要么引入整套 MSYS2/Cygwin 模拟层（伴随着隐式 `/c/...` 路径改写），要么启动 WSL 虚拟机。`rawbash` 面向脚本自动化、AI Agent 执行环境与日常终端排查，目标是在原生 Windows 进程与路径体系上直接提供标准 Bash 语义：

- **零启发式路径改写**：`/F`、`/c`、`/api/v1` 等参数原样透传给外部程序；仅当重定向目标展开为单一 `/dev/null` 时映射到 `NUL`。
- **进程树原子回收**：子进程通过 `PROC_THREAD_ATTRIBUTE_JOB_LIST` 原子纳入 Windows Job Object（启用 `KILL_ON_JOB_CLOSE`，禁用 Breakaway），取消或退出时不会残留僵尸子进程。
- **原生 UTF-8 与二进制流**：内部全程 UTF-8，文件与管道直接调用 Win32 宽字符与原生句柄读写，绕过 ANSI 代码页与 CRT 文本模式篡改。
- **Shell 与工具包严格解耦**：`bash.exe` 不内置外部工具，启动时也不会静默改写 `PATH`；`bwtools.exe` 按需独立安装。

## 快速开始

### 一条命令完成全部配置（推荐）

自动完成 4 件事：① 将原生 `rawbash.exe`（含 `bash.exe` 硬链接）与 `bwtools.exe` 安装到 `%LOCALAPPDATA%\rawbash\bin`；② 以 NTFS 硬链接展开 28 个 POSIX 风格工具到 `tools\`；③ 更新用户 `PATH`（`bin` 在前、`tools` 追加到末尾，不覆盖用户原有 `git`/`rg`/`python`/GNU 工具）；④ 将全局 Agent Skill（`SKILL.md`）安装到 `%USERPROFILE%\.agents\skills\rawbash\` 以及已检测到的 `.claude` / `.codex` / `.cursor` / `.gemini` 全局技能目录：

**通过 npm（Node.js >= 18，零 `postinstall` 下载脚本）：**

```powershell
npx @rawbash/cli install
```

**通过 PowerShell（零依赖，自动校验 SHA-256）：**

```powershell
irm https://raw.githubusercontent.com/Haruhiyuki/rawbash/main/scripts/install.ps1 | iex
```

重开终端即可直接使用 `rawbash`（绝不与 WSL 的 `System32\bash.exe` 冲突）以及 `ls`、`grep`、`find`、`sed`、`diff`：

```powershell
rawbash
rawbash -euo pipefail -c 'find src -name "*.c" | xargs grep -n "main"'
```

随时体检或彻底卸载（自动清理安装目录、用户 `PATH` 条目与全局 Skill）：

```powershell
npx @rawbash/cli doctor
npx @rawbash/cli uninstall
# 或使用 PowerShell：
.\scripts\install.ps1 -Uninstall
```

### 在 Node.js / TypeScript Agent 宿主中编程接入

```ts
import { spawn } from 'node:child_process';
import { bashPath, createShellEnv } from '@rawbash/cli';

// 按需展开 bwtools 硬链接并追加到子进程 PATH 末尾，不污染全局环境
const env = createShellEnv();
spawn(bashPath!, ['-euo', 'pipefail', '-c', 'ls -la && git status'], { env, stdio: 'inherit' });
```

### 免安装便携用法

也可直接从任意目录单独运行 `bash.exe` 或 `bwtools.exe`：

```powershell
.\bash.exe -euo pipefail -c 'echo "$((1 + 2))"'
.\bwtools.exe ls -la
.\bwtools.exe --install C:\tools\bwtools-bin
```

如需高速代码检索，将官方单文件 `rg.exe`（ripgrep）放入 `PATH` 即可配合使用；如只需单独安装 Agent Skill，可执行 `npx skills add Haruhiyuki/rawbash`。

## 功能概览

- **Bash 5.2 核心语言**：词法/语法分析、管道（`PIPESTATUS`、`pipefail`）、复合语句（`if`/`for`/`((...))`/`while`/`until`/`case`/函数/子 shell/花括号组）、索引与关联数组、从左到右交错展开（`$var`、`${...}`、`$(...)`、`$((...))`）、花括号展开、路径通配（`nullglob`/`dotglob`/`globstar`/`nocaseglob`）、`[[ ... =~ ... ]]`、重定向、heredoc/herestring、`trap`、`set`、`shopt`（含 `cdspell` 与默认关闭的 `igncr`）。
- **进程替换**：支持 `<(cmd)` 与 `>(cmd)`，Windows 下由仅当前用户 SID 可访问的 Named Pipe 实现（POSIX 宿主测试使用私有 FIFO）。
- **作业与信号控制**：后台运行（`&`）、`jobs`、`wait`、`kill`（支持 `kill -0` 存活探测）。
- **交互体验**：原生按键行编辑（Win32 `ReadConsoleInputW` + VT100）、Emacs/Readline 快捷键、CJK/Emoji `wcwidth` 光标计算、`Ctrl+R` 反向搜索历史、命令/变量/路径 Tab 补全（Windows 路径与 `PATH` 命令忽略大小写匹配）、`help` 内建命令，以及仅在交互模式下触发的命令拼写提示。
- **`bwtools.exe` 28 个命令**：`basename`、`cat`、`cp`、`cut`、`diff`、`dirname`、`env`、`find`、`grep`、`head`、`ls`、`mkdir`、`mktemp`、`mv`、`realpath`、`rm`、`rmdir`、`sed`、`seq`、`sleep`、`sort`、`tail`、`tee`、`touch`、`tr`、`uniq`、`wc`、`xargs`，全部支持 `--help` 与标准退出码。

完整命令清单与快捷键见 [docs/reference.md](docs/reference.md)，底层架构与 Win32 实现细节见 [docs/design.md](docs/design.md)。

## 明确的非目标与 Windows 平台边界

`rawbash` 选择直面真实的 Windows 内核语义，不做脆弱的 POSIX 假抽象：

- **不做路径改写**：没有 `/c/Users/...` 虚拟根，也不做启发式参数转换。
- **不支持 `Ctrl+Z` / `SIGTSTP` 挂起与 `fg`/`bg`**：Windows 内核没有与 POSIX 终端作业挂起等价的安全机制。
- **不保留脱离 Shell 的孤儿后台进程**：因启用 Job Object `KILL_ON_JOB_CLOSE`，`bash.exe` 退出时其拉起的子进程树会一并终止。
- **不向外部进程注入高位 FD 3+**：Shell 内部高位 FD（如 `exec 3>file`、`cmd >&3`）正常工作，但不伪造外部 UCRT 程序的 C fd 3。
- **`.bat`/`.cmd` 保守参数校验**：批处理路径允许包含括号（如 `Program Files (x86)`），但参数若含 `cmd.exe` 元字符（`" % ! ^ & | < > ( )`）或控制字符（水平制表符 `\t` 除外）会在启动前直接报错，防止批处理二次解析注入。
- **进程替换生命周期限定在所属命令内**：不支持通过 `exec 3< <(cmd)` 将进程替换通道持久化跨命令使用。
- **不打包第三方工具**：`git`、`rg`、`jq`、`python`、`node` 由用户 `PATH` 提供；Windows 10 1809+ 的 `System32` 自带 `curl.exe` 与 `tar.exe`，安装 Windows OpenSSH Client 可选功能（`System32\OpenSSH`）后 `ssh.exe` 可直接通过 `PATH` 调用。

## 构建与测试

依赖 CMake >= 3.20、Ninja 及 C11 编译器（MSVC、MinGW-w64 GCC 或 Clang），所有编译警告均视为错误。

### Windows 原生构建（MSVC）

```powershell
cmake -S . -B build-msvc -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-msvc
ctest --test-dir build-msvc --output-on-failure
```

### macOS / Linux 宿主测试（ASan/UBSan + GNU Bash 差分测试）

```bash
cmake -S . -B build-host -G Ninja -DRAWBASH_ENABLE_ASAN=ON
cmake --build build-host
ctest --test-dir build-host --output-on-failure
```

包含 19 组 C 单元/CLI 测试套件；当环境中存在 GNU Bash 5+ 时（已针对 GNU Bash 5.2 验证；macOS 需通过 Homebrew 安装 `bash`，系统自带 `/bin/bash` 为 3.2），还会自动注册 `difftest_gnu_bash`（82 项差分用例，`tests/difftest/run_difftest.sh`）。可通过 `ctest --test-dir build-host -N` 确认差分套件已注册。

### macOS / Linux 交叉编译 Windows x86_64（MinGW-w64）

```bash
cmake -S . -B build-win64 -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build-win64
```

产物位于 `build-win64/src/bash.exe` 与 `build-win64/tools/bwtools/bwtools.exe`。

> 测试范围说明：macOS/Linux 下的 ASan/UBSan 测试通过 `src/pal/host_posix/` 验证共享引擎与 `bwtools` 逻辑；Windows 内核相关路径（Named Pipe、Job Object、ConPTY、`CreateProcessW`）由 `tests/win32/test_win32_e2e.c` 及 GitHub Actions `windows-latest` CI（MSVC + MinGW UCRT64，含 PE 导入表白名单校验）实机验证。

## 目录结构

```text
src/
  base/        Arena、StrBuf、引用计数 Map、UTF-8/UTF-16、wcwidth
  pal/         平台抽象层：命令行/环境/路径编解码、win32/、host_posix/
  frontend/    上下文感知词法器、递归下降解析器、持久化 AST
  expand/      交错展开器、64 位算术、Glob、有界 ERE 正则
  runtime/     ShellContext、变量与数组、虚拟 FD 表、管道、作业、trap
  builtins/    38 个 Bash 内建命令
  lineedit/    原始按键行编辑、历史、Ctrl+R 搜索、Tab 补全
  main.c       命令行入口与交互循环
tools/
  bwtools/     独立的 28 命令单文件 POSIX 工具包
packages/
  rawbash/     npm 一键安装 CLI（`npx @rawbash/cli install`）与 Node.js SDK
  win32-x64/   Windows x86_64 原生二进制平台包（`@rawbash/win32-x64`）
scripts/
  install.ps1  零依赖 PowerShell 一键安装 / 卸载脚本
skills/
  rawbash/     面向 Windows Coding Agent 的全局 Skill（`SKILL.md`）
tests/
  probe/       原生子进程测试探针
  unit/        C 单元测试套件
  difftest/    82 项 GNU Bash 差分测试
  win32/       Windows 专用 ConPTY、Job Object 与进程端到端测试
```

## 开源协议

[MIT](LICENSE)
