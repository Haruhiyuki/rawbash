# Architecture & Technical Design

This document records the core invariants, Win32 implementation choices, and explicit platform boundaries of `bash-win`.

## 1. Compatibility Baseline & Constraints

- **Language target**: GNU Bash 5.2 semantics (differential suite runs under `LC_ALL=C.UTF-8`).
- **OS target**: Windows 10 (1809+) `x86_64` / `arm64`.
- **Runtime dependencies**: Windows system DLLs only (`KERNEL32.dll`, `ADVAPI32.dll`, and Windows UCRT). No `_Thread_local` (avoids pulling `libwinpthread-1.dll` under MinGW), no `TerminateThread`, and no third-party libraries.
- **Strict decoupling**: `bash.exe` never embeds external utilities, never falls back to `bwtools.exe`, and never mutates `PATH` on startup.

## 2. Core Win32 Subsystems

### Process Spawning & Command-Line Encoding (`src/pal/bw_pal_codec.c`, `src/pal/win32/`)

- **Native executables (`.exe` / `.com`)**: resolved to an absolute path passed via `lpApplicationName`. UTF-16 command lines are encoded with the exact inverse of MSVC/UCRT argv parsing (empty arguments as `""`, embedded quotes, `2n` backslash doubling before quotes and at closing quotes, Unicode). Enforces the 32,767 UTF-16 code-unit limit before spawning.
- **Batch wrappers (`.bat` / `.cmd`)**: executed via `%SystemRoot%\System32\cmd.exe /d /v:off /s /c`. Path validation permits parentheses so standard paths such as `C:\Program Files (x86)\...` work; caller arguments reject control characters (except horizontal tab `\t`, which is quoted) and `cmd.exe` metacharacters (`" % ! ^ & | < > ( )`) and enforce the 8,191-character limit before spawning.
- **Shebang scripts (`#!`)**: parsed in the PAL and dispatched to the resolved interpreter without relying on file associations.

### Job Object Process-Tree Ownership

- Each root shell owns a non-inheritable Job Object configured with `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` and **without** `JOB_OBJECT_LIMIT_BREAKAWAY_OK`.
- Child processes are attached atomically at `CreateProcessW` time via `PROC_THREAD_ATTRIBUTE_JOB_LIST` (no `CREATE_SUSPENDED` window).
- When `bash.exe` exits or is terminated, closing the last Job handle terminates all surviving descendants.

### Virtual FD Table & Handle Inheritance

- Regular Win32 handles are created non-inheritable.
- Every `ShellContext` maintains a refcounted virtual FD table (`fds[0..63]`). All builtins read and write exclusively through `ctx->fds`, never global `stdio` or `SetStdHandle`.
- When spawning an external process, only the target `stdin`/`stdout`/`stderr` handles are duplicated as temporary inheritable handles, deduplicated into `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`, passed with `STARTF_USESTDHANDLES | EXTENDED_STARTUPINFO_PRESENT`, and closed immediately after `CreateProcessW` returns.
- Shell-internal high FDs (`exec 3>file`, `cmd >&3`, `>out 2>&1` vs `2>&1 >out`) are supported. External UCRT C-runtime FD 3+ injection is not emulated.

### Subshells, Pipelines, Jobs & Cancellation (Without `fork()`)

- Subshells clone `ShellContext` state (deep-copying shell variables and arrays via `bw_vars_clone`, while retaining refcounted virtual FD handles, ASTs, and Job/process references) and run in worker threads.
- Pipelines launch all stages concurrently, release coordinator copies of intermediate pipe ends before waiting, and record `PIPESTATUS` and `pipefail`.
- Cancellation never calls `TerminateThread`: blocking I/O registers a `BwCancelToken` and wakes via `CancelSynchronousIo` or waitable events.
- Background jobs (`&`) track per-shell ownership (`owner_id`) and hold direct `BwProc` references so `kill %job` signals the exact handle without PID-reuse races. `kill -0` uses `WaitForSingleObject(h, 0)` on `SYNCHRONIZE` handles rather than `GetExitCodeProcess == STILL_ACTIVE` (which collides with exit code 259).

### Process Substitution (`<(cmd)` / `>(cmd)`)

- **Windows**: creates a single-instance Named Pipe (`\\.\pipe\bash-win-<r|w>-<pid>-<seq>-<64bit-random>`) with `FILE_FLAG_FIRST_PIPE_INSTANCE`, `PIPE_REJECT_REMOTE_CLIENTS`, and an explicit DACL granting access only to the current process's `TokenUser` SID. Client opens enforce `SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION`. `bw_pal_stat` uses `NMPWAIT_NOWAIT` for non-blocking cross-process liveness checks and reports accurate read/write direction.
- **Internal pumping**: the subshell always writes/reads a synchronous anonymous pipe while an overlapped pump thread bridges to the Named Pipe, preventing child processes from inheriting overlapped handles and allowing immediate abort when an endpoint is never opened (e.g., `echo <(echo hi)`).
- **Lifecycle**: endpoints are scoped to their enclosing command. Normal `>(cmd)` completion drains buffered bytes before signalling EOF. Persisting a process substitution across commands via `exec 3< <(cmd)` is rejected.

### Console Mode & Interactive Line Editing

- The interactive loop switches console mode once per prompt/foreground transition (`bw_console_enter_edit` / `bw_console_enter_foreground`), never per child process.
- Edit mode reads `ReadConsoleInputW` events (handling UTF-16 surrogate pairs, Alt+Numpad releases, and ConPTY CRLF/modifier sequences) and enables VT100 output with `DISABLE_NEWLINE_AUTO_RETURN`, tracking dirty handles individually for restoration on exit.
- Dynamic `PS1` fields (`\w`, `\W`, `\u`, `\h`) sanitize control characters so directory names or usernames cannot inject terminal CSI sequences.

### Expansion, Paths, Environment & Byte Streams

- **Expansion order**: Brace → Tilde → Left-to-right interleaved Parameter / `$((...))` / `$(...)` / `<(...)` / `>(...)` → IFS word splitting → Glob → Quote removal.
- **Path handling**: `ctx->cwd` is tracked per shell context without calling process-global `SetCurrentDirectoryW`. Long paths automatically normalize to `\\?\` / `\\?\UNC\` on Windows. Zero heuristic path rewriting is performed.
- **Environment**: shell variables are case-sensitive internally; Windows `Path` imports as `PATH`, `HOME` and `TMPDIR` fall back case-insensitively from `USERPROFILE` and `TEMP`/`TMP` (exported), and exported UTF-16 environment blocks deduplicate case-insensitively while preserving `=C:` drive entries.
- **Binary streams**: file and pipe I/O use raw binary handles. `\r` is preserved unless the user explicitly enables `shopt -s igncr` (which strips `\r` before `\n` in `$(...)` and newline-delimited `read`).

## 3. Standalone Utility Bundle (`tools/bwtools/`)

- Implements familiar POSIX command-line interfaces (`ls`, `grep`, `find`, `sed`, `diff`, `rm`, etc.) directly on native Win32 APIs (`src/pal/win32/`) — no POSIX compatibility layer or emulation DLL.
- Shares only `bashwin_base`, `bashwin_pal`, and `bashwin_pattern` (no shell frontend/runtime linkage).
- Uses `bw_fd_open_raw` so ordinary file arguments are never silently mapped (`/dev/null` stays literal).
- `--install <dir>` creates real `.exe` entry points via same-volume hard links (copy fallback), refuses to overwrite existing files, and rolls back on partial failure.
- Unknown flags and unsupported expressions fail fast with non-zero exit codes rather than silently doing partial work.

## 4. Distribution, One-Command Installer & Agent Skill (`packages/`, `scripts/`, `skills/`)

To keep `bash.exe` completely free of embedded tools and implicit `PATH` mutation while still offering an out-of-the-box setup, installation is handled at the distribution layer:

- **Two parity installers**:
  - `npx bash-win install` (`packages/bash-win` + static `@bash-win/win32-x64` optional dependency — zero `postinstall` network scripts);
  - `scripts/install.ps1` (zero-dependency PowerShell installer downloading GitHub Release `.zip` with SHA-256 verification).
- **Installed layout (`%LOCALAPPDATA%\bash-win\`)**:
  - `bin\bash.exe`, `bin\bwtools.exe`, plus a same-volume hard-link alias `bin\bwbash.exe` (0 extra disk space). Because Windows searches Machine `PATH` before User `PATH`, `C:\Windows\System32\bash.exe` (WSL stub) shadows User `PATH` for `bash`; invoking `bwbash` always reaches native `bash-win` without colliding with WSL, Git Bash, or npm's `bash-win` CLI.
  - `tools\` populated by `bwtools.exe --install` (28 hard-linked `.exe` utilities).
  - `install-manifest.json` recording installed paths and skill files so `uninstall` cleanly removes everything without residue.
- **Lossless User `PATH` update**: reads and writes `HKCU:\Environment\Path` with `DoNotExpandEnvironmentNames` to preserve `REG_EXPAND_SZ` and `%...%` variables, prepends `bin\` and appends `tools\` (keeping existing user tools higher priority), and broadcasts `WM_SETTINGCHANGE`.
- **Global Agent Skill (`skills/bash-win/SKILL.md`)**: installed to `%USERPROFILE%\.agents\skills\bash-win\SKILL.md` plus auto-detected existing agent home directories (`.claude`, `.codex`, `.cursor`, `.gemini\antigravity`, `.gemini\config`) without creating unused directories.
- **Node.js / TypeScript SDK (`packages/bash-win`)**: exposes `bashPath`, `bwtoolsPath`, `skillPath`, `ensureToolsDir()`, and `createShellEnv()` so Agent harnesses can spawn native `bash.exe` with `bwtools` appended only to the child process `PATH`.

## 5. Verification Matrix

- **macOS / Linux (`BASHWIN_ENABLE_ASAN=ON`)**: 19 C unit/CLI test targets covering base structures, Win32 codec algorithms, POSIX PAL, lexer/parser, expander, line editor, runtime, CLI builtins, and all 28 `bwtools` commands; plus `difftest_gnu_bash` (82 differential cases, registered when GNU Bash 5+ is present on `PATH`, verified against GNU Bash 5.2). Run `ctest --test-dir build-host -N` to confirm `difftest_gnu_bash` is registered.
- **Windows (`windows-latest` CI — MSVC + MinGW UCRT64)**: native unit suites, `tests/win32/test_win32_e2e.c` (ConPTY, Job Object tree kill, probe E2E), and automated PE import-table whitelist enforcement (`kernel32.dll`, `advapi32.dll`, `msvcrt.dll`, `ucrtbase.dll`, `api-ms-win-crt-*.dll`).
