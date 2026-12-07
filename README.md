# rawbash

English | [简体中文](README.zh-CN.md)

A native Windows GNU Bash 5.2 compatible shell written from scratch in pure C11, with an optional standalone utility bundle (`bwtools.exe`).

No WSL, no Cygwin, no MSYS2 runtime, and no third-party DLLs. Both stripped x86_64 binaries link only against Windows system libraries (`KERNEL32.dll`, `ADVAPI32.dll`, and Windows UCRT).

| Binary | Size (x86_64, stripped) | Scope |
|---|---|---|
| `bash.exe` (`rawbash.exe`) | ~322 KB | GNU Bash 5.2 compatible shell, 38 builtins, interactive line editor |
| `bwtools.exe` | ~217 KB | Optional decoupled toolkit with 28 standard POSIX-style utilities built directly on native Win32 APIs (zero compatibility layer) |

## Why

Running Unix shell commands on Windows usually means pulling in a full MSYS2/Cygwin layer (with implicit `/c/...` path rewriting) or booting WSL. `rawbash` targets automation, coding agents, and local terminals that want standard Bash syntax on top of raw Windows processes and paths:

- **Zero path rewriting.** Arguments such as `/F`, `/c`, or `/api/v1` are passed to external programs untouched. Only a single redirection target `/dev/null` maps to `NUL`.
- **Clean process-tree cleanup.** Child processes are atomically attached to a Windows Job Object with `KILL_ON_JOB_CLOSE` (breakaway disabled), so cancelling or exiting the shell does not leave orphaned background processes.
- **Native UTF-8 and binary I/O.** Internal strings and redirections use raw Win32 handles and UTF-8/UTF-16 conversion rather than legacy ANSI codepages or CRT text mode.
- **Strict shell/tool separation.** `bash.exe` does not bundle external utilities or silently mutate `PATH`. `bwtools.exe` is completely independent and opt-in.

## Quick Start

### One-command install (recommended)

Installs native `rawbash.exe` (+ `bash.exe` hard link) and `bwtools.exe` into `%LOCALAPPDATA%\rawbash\bin`, expands all 28 POSIX-style utilities into `tools\` (NTFS hard links), updates Windows User `PATH` (`bin` first, `tools` last so existing tools keep priority), and places the global Agent Skill (`SKILL.md`) into `%USERPROFILE%\.agents\skills\rawbash\` (plus any detected `.claude`, `.codex`, `.cursor`, or `.gemini` skill directories):

**Via npm (Node.js >= 18, zero `postinstall` downloads):**

```powershell
npx @rawbash/cli install
```

**Via PowerShell (zero dependencies, verifies SHA-256):**

```powershell
irm https://raw.githubusercontent.com/Haruhiyuki/rawbash/main/scripts/install.ps1 | iex
```

Open a new terminal and use `rawbash` (never collides with WSL's `System32\bash.exe`), `ls`, `grep`, `find`, `sed`, and `diff` right away:

```powershell
rawbash
rawbash -euo pipefail -c 'find src -name "*.c" | xargs grep -n "main"'
```

Check installation health or uninstall cleanly at any time:

```powershell
npx @rawbash/cli doctor
npx @rawbash/cli uninstall
# Or with PowerShell:
.\scripts\install.ps1 -Uninstall
```

### Programmatic use in Node.js / TypeScript Agent Harnesses

```ts
import { spawn } from 'node:child_process';
import { bashPath, createShellEnv } from '@rawbash/cli';

// Expands bwtools on demand and appends it to the end of child PATH
const env = createShellEnv();
spawn(bashPath!, ['-euo', 'pipefail', '-c', 'ls -la && git status'], { env, stdio: 'inherit' });
```

### Manual / portable usage (without installing)

Run `bash.exe` or `bwtools.exe` directly from any folder:

```powershell
.\bash.exe -euo pipefail -c 'echo "$((1 + 2))"'
.\bwtools.exe ls -la
.\bwtools.exe --install C:\tools\bwtools-bin
```

For fast repository search alongside `rawbash`, drop an official static `rg.exe` (ripgrep) anywhere in `PATH`. To install only the Agent Skill via the Skills CLI: `npx skills add Haruhiyuki/rawbash`.

## Features

- **Bash 5.2 core**: lexer/parser, pipelines (`PIPESTATUS`, `pipefail`), compound commands (`if`, `for`, `((...))`, `while`, `until`, `case`, functions, subshells, brace groups), arrays (indexed & associative), left-to-right interleaved expansion (`$var`, `${...}`, `$(...)`, `$((...))`), brace expansion, globbing (`nullglob`, `dotglob`, `globstar`, `nocaseglob`), `[[ ... =~ ... ]]`, redirections, heredocs/herestrings, `trap`, `set`, `shopt` (including `cdspell` and opt-in `igncr`).
- **Process substitution**: `<(cmd)` and `>(cmd)` backed by per-user DACL-restricted Win32 Named Pipes on Windows (private FIFOs on POSIX host tests).
- **Job & signal control**: background execution (`&`), `jobs`, `wait`, `kill` (including `kill -0` liveness checks).
- **Interactive UX**: raw-key line editor (Win32 `ReadConsoleInputW` + VT100), Emacs/Readline shortcuts, CJK/Emoji `wcwidth` rendering, `Ctrl+R` reverse history search, command/variable/path Tab completion (case-insensitive for Windows filesystem paths and `PATH` commands), `help` builtin, and interactive-only command-not-found spelling suggestions.
- **28 utilities in `bwtools.exe`**: `basename`, `cat`, `cp`, `cut`, `diff`, `dirname`, `env`, `find`, `grep`, `head`, `ls`, `mkdir`, `mktemp`, `mv`, `realpath`, `rm`, `rmdir`, `sed`, `seq`, `sleep`, `sort`, `tail`, `tee`, `touch`, `tr`, `uniq`, `wc`, `xargs` — each with `--help` and standard POSIX exit codes.

See [docs/reference.md](docs/reference.md) for the full command and keybinding reference, and [docs/design.md](docs/design.md) for architecture and Win32 implementation details.

## Non-Goals & Windows Boundaries

`rawbash` deliberately exposes real Windows semantics rather than faking a POSIX kernel:

- **No heuristic path conversion** (no `/c/Users/...` virtual mounts or `MSYS_NO_PATHCONV` hacks).
- **No `Ctrl+Z` / `SIGTSTP` job suspension (`fg`/`bg`)** — Windows has no safe equivalent to POSIX terminal job suspension.
- **No detached daemons surviving shell exit** — Job Object `KILL_ON_JOB_CLOSE` terminates the child process tree when `bash.exe` exits.
- **No external FD 3+ inheritance** — shell-internal high FDs (`exec 3>file`, `cmd >&3`) work, but arbitrary C FD numbers >= 3 are not injected into external UCRT processes.
- **Conservative `.bat`/`.cmd` argument validation** — batch paths may contain parentheses (e.g. `Program Files (x86)`), while arguments containing `cmd.exe` metacharacters (`" % ! ^ & | < > ( )`) or control characters (other than horizontal tab `\t`) are rejected before launch to prevent batch command injection.
- **Scoped process substitution** — `<(cmd)` / `>(cmd)` are scoped to their enclosing command; persisting them across commands via `exec 3< <(cmd)` is rejected.
- **No bundled third-party tools** — tools like `git`, `rg`, `jq`, `python`, `node` come from your `PATH`. Windows 10 1809+ ships `curl.exe` and `tar.exe` in `System32`; `ssh.exe` is available via `PATH` when the Windows OpenSSH Client optional feature (`System32\OpenSSH`) is installed.

## Building & Testing

Requires CMake >= 3.20, Ninja, and a C11 compiler (MSVC, MinGW-w64 GCC, or Clang). Compiler warnings are treated as errors.

### Windows (MSVC)

```powershell
cmake -S . -B build-msvc -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-msvc
ctest --test-dir build-msvc --output-on-failure
```

### macOS / Linux (host engine tests + ASan/UBSan + GNU Bash differential suite)

```bash
cmake -S . -B build-host -G Ninja -DRAWBASH_ENABLE_ASAN=ON
cmake --build build-host
ctest --test-dir build-host --output-on-failure
```

This runs 19 C unit/CLI suites, plus `difftest_gnu_bash` (82 differential cases against GNU Bash in `tests/difftest/run_difftest.sh`) when GNU Bash 5+ is available (verified against GNU Bash 5.2; on macOS install Homebrew `bash` since `/bin/bash` is 3.2). Check `ctest --test-dir build-host -N` to confirm `difftest_gnu_bash` is registered.

### Cross-compiling Windows x86_64 from macOS / Linux (MinGW-w64)

```bash
cmake -S . -B build-win64 -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build-win64
```

Output binaries are in `build-win64/src/bash.exe` and `build-win64/tools/bwtools/bwtools.exe`.

> Note on testing: host ASan/UBSan tests exercise the shared shell engine and `bwtools` against `src/pal/host_posix/`. Win32-specific kernel behavior (Named Pipes, Job Objects, ConPTY, `CreateProcessW`) is covered by `tests/win32/test_win32_e2e.c` and GitHub Actions `windows-latest` CI (MSVC + MinGW UCRT64, including PE DLL import verification).

## Project Layout

```text
src/
  base/        Arena, StrBuf, refcounted map, UTF-8/UTF-16, wcwidth
  pal/         Platform abstraction: argv/env/path codec, win32/, host_posix/
  frontend/    Context-aware lexer, recursive-descent parser, persistent AST
  expand/      Interleaved expander, 64-bit arithmetic, glob, bounded ERE
  runtime/     ShellContext, variables/arrays, virtual FDs, pipelines, jobs, traps
  builtins/    38 Bash builtins
  lineedit/    Raw-key editor, history, Ctrl+R search, Tab completion
  main.c       CLI entry point and interactive loop
tools/
  bwtools/     Standalone 28-command multicall POSIX utility binary
packages/
  rawbash/     npm installer CLI (`npx @rawbash/cli install`) and Node.js SDK
  win32-x64/   Platform binary package (`@rawbash/win32-x64`)
scripts/
  install.ps1  Zero-dependency PowerShell one-command installer / uninstaller
skills/
  rawbash/     Global Agent Skill (`SKILL.md`) for Windows Coding Agents
tests/
  probe/       Native child-process test probe
  unit/        C unit test suites
  difftest/    82-case GNU Bash differential test harness
  win32/       Windows-only ConPTY, Job Object, and process E2E tests
```

## License

[MIT](LICENSE)
