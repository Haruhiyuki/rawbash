# AGENTS.md — bash-win 工程协作与构建规范

## 1. 项目定位与硬红线
- **目标**：纯 C（C11）从零开发的 Windows 原生 GNU Bash 5.2 兼容 Shell（Agent-First，兼顾人工 `bash` 终端排查）。
- **硬红线**：
  1. 零第三方运行时依赖、无 WSL、无 Cygwin/MSYS2 兼容层、不内置任何 bash 以外的工具（禁内置 `ls`/`grep`/`sed`/Git/插件/AI 私有参数）；
  2. 最低目标平台 Windows 10 (1809+)；Windows 正式产物仅依赖系统 UCRT + `kernel32.lib`（按需 `advapi32.lib`）；
  3. 禁止使用 `TerminateThread` 强杀线程；禁止在并发线程中调用全局 `SetCurrentDirectoryW` 或 `SetStdHandle`；
  4. 日常 Win32 句柄默认不可继承，子进程启动时用临时可继承副本 + 去重 `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` 并在 `CreateProcessW` 返回后立即关闭副本；
  5. Job Object 禁用 `JOB_OBJECT_LIMIT_BREAKAWAY_OK`，通过 `PROC_THREAD_ATTRIBUTE_JOB_LIST` 原子纳入，开启 `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`；
  6. 零启发式路径改写（绝不把 `/F`、`/c` 转成 Windows 路径）；`/dev/null -> NUL` 仅在重定向目标词展开得单一目标后匹配。

## 2. 目录归属
- `src/base/`：Arena、StrBuf、ByteSlice、COW/RC HashMap、UTF-8 编解码
- `src/pal/`：`pal.h` 抽象契约 + `pal_codec.c`（纯算法 argv/env/cwd，双平台编译测试）+ `win32/`（正式 Win32 实现）+ `host_posix/`（仅 macOS/Linux 主机单测用，绝不进入 Windows 产物）
- `src/frontend/`：上下文感知 Lexer、递归下降 Parser、WordParts AST 与持久化 AST 提升
- `src/expand/`：左到右交错展开（参数/算术/命令替换同阶段求值）、`$((...))`、Glob、子集 ERE
- `src/runtime/`：`ShellContext`、变量/作用域/数组、虚拟 FD 表、`ExecFlow`、混合管道、`trap`
- `src/builtins/`：GNU Bash 内建命令（一律读写 `ctx->fds`，禁用全局 `printf`/`stdout`）
- `src/lineedit/`：原生按键控制台行输入、Emacs 快捷键、历史搜索与 Tab 补全
- `tools/bwtools/`：独立可解耦的 28 命令单文件工具包（POSIX 命令行规范，原生 Win32 实现，仅依赖 `base`/`pal`/`pattern`）
- `packages/`、`scripts/`、`skills/`：一键分发层（npm 双包与 SDK、`install.ps1`、全局 Agent Skill `skills/bash-win/SKILL.md`）
- `tests/`：`probe/`（原生测试探针）、`unit/`（C 单元测试）、`difftest/`（GNU Bash 5.2 差分测试）、`win32/`（真机专项测试）

## 3. 常用构建与验证命令
- **macOS/Linux 主机构建与 ASan/UBSan 回归**：
  ```bash
  cmake -S . -B build-host -G Ninja -DBASHWIN_ENABLE_ASAN=ON
  cmake --build build-host
  ctest --test-dir build-host --output-on-failure
  ```
- **macOS 交叉编译 Windows x86_64（需 `x86_64-w64-mingw32-gcc`）**：
  ```bash
  cmake -S . -B build-win64 -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake
  cmake --build build-win64
  ```
- **Windows 原生 MSVC 构建与测试**：
  ```powershell
  cmake -S . -B build-msvc -G Ninja
  cmake --build build-msvc
  ctest --test-dir build-msvc --output-on-failure
  ```

## 4. 代码质量与协作规范
- 编译器警告视为错误：C11 标准，开启 `-Wall -Wextra -Wpedantic`（MSVC `/W4`），零编译警告；
- 所有 C 文件采用 LF 行尾、UTF-8 无 BOM、4 空格缩进；
- 禁止在 Codex 子任务内执行 `git commit` / `git push`；临时编译产物放 `/tmp/bash-win-*` 或项目外并在验证后清理；
- 详见 `docs/design.md` 中的核心语义契约与已声明平台差异，以及 `docs/reference.md` 中的命令与快捷键清单。
