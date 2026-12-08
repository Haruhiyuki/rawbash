# rawbash

English | [简体中文](README.zh-CN.md)

A Bash 5.2–compatible shell for Windows, written from scratch in C11. It runs directly on Win32 — no WSL, Cygwin, or MSYS2 — and ships as a single ~354 KB executable.

An optional companion, `bwtools.exe`, bundles 36 common Unix utilities (`ls`, `grep`, `find`, `awk`, `sed`, `diff`, `sha256sum`, `timeout`, …) into one ~289 KB binary.

```powershell
rawbash --tools-first -euo pipefail -c 'find src -name "*.c" | xargs grep -n main'
```

## Why rawbash

Bash on Windows usually means either emulating a POSIX system (Git Bash, MSYS2, Cygwin) or running Linux in a VM (WSL). rawbash takes a different route: it speaks Bash, but works directly with ordinary Windows processes, paths, and files.

- **Zero path rewriting.** `/F`, `/c`, and `/api/v1` reach programs exactly as typed — no `/c/Users/...` mount table. Shell redirections support `/dev/null`, `/dev/stdin`, `/dev/stdout`, `/dev/stderr`, and `/dev/fd/N`; use `mktemp` or `"${TMPDIR:?}"` for temp files and `;` for `PATH` (`export PATH="$PWD/bin${PATH:+;$PATH}"`).
- **Native Windows + POSIX interop.** Bare commands like `npm` or `npx` prefer sibling `.exe`/`.cmd` wrappers over POSIX shims, while standalone `./scripts/verify.sh` scripts with `#!/bin/sh`, `#!/bin/bash`, or `#!/usr/bin/env <prog>` execute natively without triggering WSL's `System32\bash.exe`.
- **No orphaned processes.** Every child process joins a Windows Job Object (`KILL_ON_JOB_CLOSE`), so exiting the shell or timing out tears down the entire process tree cleanly.
- **UTF-8 and binary-safe I/O.** Pipes and redirections use raw Win32 handles. Output is never mangled by console code pages or CRT text mode.
- **Small and self-contained.** Both binaries depend only on system DLLs (`KERNEL32`, `ADVAPI32`, and the UCRT).

Built for coding agents and CI/automation first, and equally comfortable as a daily interactive shell.

## Install

```powershell
# With npm (installs rawbash, 36 standalone tools, rawbash-mcp, rawbash-upgrade & Agent Skill)
npx @rawbash/cli install

# Or without Node.js (PowerShell)
irm https://raw.githubusercontent.com/Haruhiyuki/rawbash/main/scripts/install.ps1 | iex
```

This installs under `%LOCALAPPDATA%\rawbash`, adds it to your user `PATH`, and configures the Agent Skill (see below). Open a new terminal and run `rawbash`.

By default, the 36 utilities are appended to the **end** of `PATH`, so tools you already have (`git`, `rg`, GNU coreutils) keep precedence. Pass `--tools-first` (or set `RAWBASH_TOOLS_PRECEDENCE=before-system32`) when you want POSIX `find`, `sort`, and `timeout` to win over Windows `System32` while keeping your own tools ahead.

```powershell
npx @rawbash/cli upgrade     # upgrade in place (or run `rawbash-upgrade`)
npx @rawbash/cli doctor      # check installation and updates
npx @rawbash/cli uninstall   # remove it, including PATH entries
```

Interactive sessions show a one-line notice when a newer release is cached (zero network overhead inside `bash.exe`; set `RAWBASH_NO_UPDATE_CHECK=1` to disable).

For portable use without installing, download the zip from [Releases](https://github.com/Haruhiyuki/rawbash/releases) and run `rawbash.exe` / `bash.exe` directly.

> **Why `rawbash` and not `bash`?** Windows ships its own `System32\bash.exe` (the WSL launcher) earlier in `PATH`. The installer also places a `bash.exe` next to `rawbash.exe` for scripts and subshells that call `bash` directly.

## For coding agents

rawbash supports three integration modes depending on your setup:

1. **CLI + Agent Skill** *(lowest token cost on multi-step workflows with Codex / Claude Code / Cursor / Gemini)*: the installer writes a concise `SKILL.md` to `~/.agents/skills/rawbash/` (and `.claude`, `.codex`, `.cursor`, `.gemini` when present) covering native paths, `--tools-first`, and PowerShell 5.1 UTF-8 piping.
2. **MCP Server (`rawbash-mcp`)** *(fastest, zero Skill required, bypasses PowerShell quoting completely)*: zero-dependency stdio MCP server exposing a single `bash` tool with no background daemon:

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

Or run on demand without prior install: `"command": "npx", "args": ["-y", "@rawbash/cli", "mcp", "--tools-first"]`.

3. **Embedded Node.js SDK (`@rawbash/cli`)** *(for custom agents and Electron apps; see [docs/embedding.md](docs/embedding.md))*:

```ts
import { exec } from '@rawbash/cli';

const res = await exec('find src -name "*.ts" | sort', {
  cwd: 'C:\\Projects\\my-app',
  toolsPrecedence: 'before-system32',
  timeoutMs: 30_000,
});
```

`exec()` defaults to `allowlist` environment isolation (keeping host API keys out of child processes), atomic content-hashed SDK tool caching, streaming callbacks, `AbortSignal` cancellation, and Electron `app.asar.unpacked` resolution. Low-level `bashPath` and `createShellEnv()` are also exported.

## Benchmarks (Windows 11)

### Microbenchmarks

Measured on Windows 11 (`NT 10.0.26300`) with [`benchmarks/bench.ps1`](benchmarks/bench.ps1) (30 iterations each):

| Shell | Startup (`true`, median) | 200-line pipeline (`wc -l`, median) | Binary size |
|---|---:|---:|---:|
| **rawbash** | **6.87 ms** | **23.72 ms** | **354 KB** (+ 289 KB `bwtools`) |
| Git Bash (MSYS2) | 41.55 ms (6.0x slower) | 76.29 ms (3.2x slower) | ~300+ MB install |
| Windows PowerShell 5.1 | 173.05 ms (25.2x slower) | 231.65 ms (9.8x slower) | OS built-in |

### Multi-step Coding Agent benchmark

Measured on Windows 11 with Codex CLI (`0.174.0`) on the same 16-file repo task (4 multi-module bug fixes with UTF-8 no-BOM/LF lint, cross-directory migration across Chinese and spaced paths, 150-line log analytics, config diff, strict `npm test -- --filter "order pipeline" --strict`, and `./scripts/verify.sh`):

| Mode | Steps (errors) | Wall time | Input tokens (uncached) | Output tokens |
|---|---:|---:|---:|---:|
| **`rawbash` CLI + `SKILL.md`** | **5** (0) | 80.1 s | **163,150** (**17,230**) | **2,146** |
| **`rawbash-mcp --tools-first` (no Skill)** | **5** (0) | **79.1 s** | 183,724 (29,740) | 2,720 |
| Windows PowerShell 5.1 | 6 (1) | 117.1 s | 210,279 (19,943) | 3,732 |
| `rawbash` CLI (no Skill, no MCP) | 12 (2) | 108.6 s | 349,898 (40,906) | 2,689 |

> For trivial 1–3 step local commands without `.sh` scripts or `--` argument forwarding, native PowerShell can use fewer input tokens by avoiding the initial Skill read. On multi-step engineering tasks, `rawbash` via Skill or MCP is ~32% faster, cuts output tokens by 27–42%, and avoids PowerShell's `--` parameter swallowing and default BOM/CRLF pitfalls.

## What's supported

- **Language:** pipelines (`|` and `|&`) with `PIPESTATUS` and `pipefail`, compound commands, functions, indexed and associative arrays, parameter expansion, arithmetic, brace expansion, globbing (`globstar`, `nullglob`, `dotglob`, `nocaseglob`), `[[ ... =~ ... ]]`, here-docs, `trap`, `set`, and `shopt`.
- **Process substitution:** `<(cmd)` and `>(cmd)`, backed by per-user named pipes.
- **Jobs:** `&`, `jobs`, `wait`, and `kill`.
- **Interactive use:** Emacs-style line editing, persistent cross-session history (`$HISTFILE`, `↑`/`↓`, `Ctrl+R`), Tab completion with automatic path quoting for spaces, Windows Terminal `OSC 9;9` directory sync, CJK and emoji cursor movement, and suggestions for mistyped commands.
- **44 builtins** (including `mapfile`/`readarray`, `getopts`, `pushd`/`popd`/`dirs`, `read -t`, `printf '%q'`) and **36 utilities** (including `awk`, `timeout`, `date`, `stat`, `base64`, `sha256sum`, `which`, `ln`), each with `--help`.

The full list of builtins, utilities, and key bindings is in [docs/reference.md](docs/reference.md).

## Differences from Bash on Linux

Where Windows and POSIX disagree, rawbash follows Windows:

- There's no `Ctrl+Z`, `fg`, or `bg`. Windows has no equivalent of terminal job suspension.
- Background processes end when the shell exits.
- File descriptors 3 and up work inside the shell (`exec 3>file`), but aren't passed on to external programs.
- Arguments to `.bat` and `.cmd` files can't contain characters that `cmd.exe` would reinterpret, such as `%`, `^`, `&`, or `|`.
- `<(cmd)` only lives as long as the command that uses it.
- Windows tools usually end lines with `\r\n`. Run `shopt -s igncr` to drop the `\r` when reading their output with `$(...)` or `read`.

## Building

You'll need CMake 3.20+, Ninja, and a C11 compiler (MSVC, MinGW-w64, or Clang).

```powershell
# Windows
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

```bash
# macOS / Linux, with AddressSanitizer and UBSan
cmake -S . -B build -G Ninja -DRAWBASH_ENABLE_ASAN=ON
cmake --build build
ctest --test-dir build --output-on-failure

# Cross-compile for Windows
cmake -S . -B build-win64 -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake
cmake --build build-win64
```

On macOS and Linux the engine and utilities run against a POSIX backend, so most of the codebase can be developed and sanitizer-tested there. Windows-specific behavior is covered by `tests/win32` and CI.

If GNU Bash 5 is on your `PATH`, the test suite also runs 88+ differential tests that compare rawbash's output with real Bash. macOS ships Bash 3.2, so run `brew install bash` first.

For a tour of the internals, see [docs/design.md](docs/design.md).

## Project layout

```text
src/
  base/        Strings, arenas, hash maps, UTF-8/UTF-16
  pal/         Platform layer: win32/ and host_posix/
  frontend/    Lexer and parser
  expand/      Word expansion, arithmetic, globbing, regex
  runtime/     Execution, variables, file descriptors, pipelines, jobs
  builtins/    Bash builtins
  lineedit/    Line editor, history, completion
tools/bwtools/ The 36 utilities
packages/      npm packages (@rawbash/cli, @rawbash/win32-x64)
scripts/       PowerShell installer
skills/        Agent skill
tests/         Unit, differential, and Windows end-to-end tests
```

## License

[MIT](LICENSE)
