# rawbash

<p>
  <a href="https://www.npmjs.com/package/@rawbash/cli"><img src="https://img.shields.io/npm/v/@rawbash/cli?label=npm" alt="npm" height="20"></a>
  <a href="https://github.com/Haruhiyuki/rawbash/actions/workflows/ci.yml"><img src="https://github.com/Haruhiyuki/rawbash/actions/workflows/ci.yml/badge.svg" alt="CI" height="20"></a>
  <a href="https://github.com/Haruhiyuki/rawbash/blob/main/LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue.svg" alt="License: MIT" height="20"></a>
</p>

English | [简体中文](https://github.com/Haruhiyuki/rawbash/blob/main/README.zh-CN.md)

A Bash 5.2–compatible shell for Windows, written from scratch in C11. It runs directly on Win32 — no WSL, Cygwin, or MSYS2 — and ships as a single ~354 KB executable.

An optional companion, `bwtools.exe`, bundles 36 common Unix utilities (`ls`, `grep`, `find`, `awk`, `sed`, `diff`, `sha256sum`, `timeout`, …) into one ~289 KB binary.

```powershell
'find src -name "*.ts" | xargs grep -n TODO' | rawbash -euo pipefail -s
```

## Install

```powershell
# With Node.js 18+ (also installs the MCP server and the upgrade helper)
npx @rawbash/cli install

# Without Node.js
irm https://raw.githubusercontent.com/Haruhiyuki/rawbash/main/scripts/install.ps1 | iex
```

Both install to `%LOCALAPPDATA%\rawbash`, add it to your user `PATH`, and set up an agent skill (see [For coding agents](#for-coding-agents)). Open a new terminal and run `rawbash`.

```powershell
npx @rawbash/cli upgrade     # or: rawbash-upgrade
npx @rawbash/cli doctor      # check the installation and look for updates
npx @rawbash/cli uninstall   # remove everything, including PATH entries
```

Prefer not to install anything? Download the zip from [Releases](https://github.com/Haruhiyuki/rawbash/releases), unpack it anywhere, and run `bash.exe`.

> **Why `rawbash` and not `bash`?** Windows ships its own `System32\bash.exe` (the WSL launcher), and it comes earlier in `PATH`. The installer also puts a `bash.exe` next to `rawbash.exe` for scripts that call it by that name.

## Why rawbash

Bash on Windows usually means either emulating a POSIX system (Git Bash, MSYS2, Cygwin) or running Linux in a VM (WSL). rawbash takes a different route: it speaks Bash, but works with ordinary Windows processes, paths, and files.

- **Arguments are left alone.** `/F`, `/c`, and `/api/v1` reach programs exactly as you typed them. There is no `/c/Users/...` mount table to translate through.
- **Windows tools and POSIX scripts both just work.** `npm`, `npx`, and other CLIs resolve to their `.cmd`/`.exe` wrappers. Scripts starting with `#!/bin/sh`, `#!/bin/bash`, or `#!/usr/bin/env node` run directly, without falling through to WSL.
- **No orphaned processes.** By default, every process the shell starts runs inside a Job Object, so exiting the shell or hitting a timeout takes down the whole process tree.
- **UTF-8 and binary-safe I/O.** Pipes and redirections use raw handles. Output is never mangled by code pages or CRT text mode.
- **Small, fast, self-contained.** Both binaries depend only on system DLLs (`KERNEL32`, `ADVAPI32`, and the UCRT). Startup takes about 7 ms (see [Benchmarks](#benchmarks)).

It was built with coding agents and automation in mind, and works just as well as an everyday interactive shell.

## For coding agents

On Windows, coding agents usually fall back to PowerShell, where Bash habits break in quiet ways: nested quotes get mangled on the way to native programs, and `npm test -- --grep x` loses its `--` because `npm` resolves to `npm.ps1`. rawbash gives agents the shell they already know. There are three ways to connect it:

| Option | Best for | Setup |
|---|---|---|
| **MCP server** | Any MCP client; no skill needed, never touches PowerShell quoting | Add `rawbash-mcp` to your MCP config (below) |
| **Agent skill** | Agents that read skills (Codex, Claude Code, Cursor, Gemini) | Done by the installer |
| **Node.js SDK** | Your own agent, IDE plugin, or Electron app | `npm install @rawbash/cli` |

### MCP server

`@rawbash/cli` ships a zero-dependency stdio server exposing one `bash` tool. Your client starts it on demand; there is no background daemon.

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

If your client hasn't reloaded User `PATH` yet, set `"command"` to `%LOCALAPPDATA%\rawbash\bin\rawbash-mcp.cmd` (expanded to its absolute path). The MCP `bash` tool is designed for synchronous commands whose process tree is cleaned up on exit or timeout; for persistent GUIs or services, use `rawbash --launch` outside MCP.

If you haven't installed rawbash, launch it through `npx` instead:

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

### Agent skill

The installer writes a short `SKILL.md` to `~/.agents/skills/rawbash/`, plus `.claude`, `.codex`, `.cursor`, or `.gemini` if those exist. It tells agents that rawbash is available, how to call it from PowerShell, and where it differs from Git Bash.

### Node.js SDK

```ts
import { exec } from '@rawbash/cli';

const res = await exec('find src -name "*.ts" | sort', {
  cwd: 'C:\\Projects\\my-app',
  timeoutMs: 30_000,
});
```

`exec()` passes only an allowlist of environment variables by default, so API keys on the host don't leak into agent commands. It also supports streaming callbacks, `AbortSignal` cancellation, and output size limits, and cleans up the whole process tree on timeout. See [docs/embedding.md](https://github.com/Haruhiyuki/rawbash/blob/main/docs/embedding.md) for the full API, including Electron packaging.

### About `--tools-first`

The installer appends `tools` to your Windows User `PATH`. Inside rawbash, the SDK and MCP, the default `before-system32` places those utilities just before `System32`. POSIX `find`, `sort` and `timeout` take priority over Windows versions while earlier entries keep their order. `--tools-first` remains a compatibility alias for this default. Use `rawbash --tools=off -c 'type -P find'` to keep the inherited order or set `RAWBASH_TOOLS_PRECEDENCE=off` for native rawbash and MCP.

## Keeping a Windows app running

For a GUI or long-running service, run `rawbash --launch [--cwd DIR] [--log FILE] -- PROGRAM [ARG ...]` directly from PowerShell. For example, `rawbash --launch -- notepad.exe "notes.txt"` prints the PID and returns immediately. Input is closed to user interaction and output is discarded unless you supply an append log. Arrange shutdown yourself.

Ordinary shell commands, SDK and MCP calls clean up their process trees. Neither `&` nor `nohup` nor redirection changes that. A nested launch remains subject to the outer Windows job.

## Benchmarks

Measured on Windows 11 (`NT 10.0.26300`) with [`benchmarks/bench.ps1`](https://github.com/Haruhiyuki/rawbash/blob/main/benchmarks/bench.ps1), 30 iterations each:

| Shell | Startup (`true`, median) | 200-line pipeline (`wc -l`, median) | Size |
|---|---:|---:|---:|
| **rawbash** | **6.87 ms** | **23.72 ms** | **354 KB** (+ 289 KB `bwtools`) |
| Git Bash (MSYS2) | 41.55 ms (6.0× slower) | 76.29 ms (3.2× slower) | ~300+ MB install |
| Windows PowerShell 5.1 | 173.05 ms (25.2× slower) | 231.65 ms (9.8× slower) | built in |

We also gave Codex CLI the same multi-step engineering task (fix four bugs, migrate a config key across Chinese and space-containing paths, summarize logs, pass lint, tests, and a verify script) under each setup. All four runs completed the task:

| Agent setup | Tool calls (failed) | Wall time | Input tokens | Output tokens |
|---|---:|---:|---:|---:|
| rawbash + skill | 5 (0) | 80 s | 163 K | 2.1 K |
| rawbash MCP, no skill | 5 (0) | 79 s | 184 K | 2.7 K |
| PowerShell only | 6 (1) | 117 s | 210 K | 3.7 K |
| rawbash on `PATH`, no skill or MCP | 12 (2) | 109 s | 350 K | 2.7 K |

These are single runs, so treat them as indicative rather than precise. For very short tasks (one or two commands), PowerShell alone can be cheaper because there's no skill to read first. Setup, task details, and caveats are in [docs/agent-benchmark.md](https://github.com/Haruhiyuki/rawbash/blob/main/docs/agent-benchmark.md).

## What's supported

- **Language:** pipelines (`|` and `|&`) with `PIPESTATUS` and `pipefail`, compound commands, functions, indexed and associative arrays, parameter expansion, arithmetic, brace expansion, globbing (`globstar`, `nullglob`, `dotglob`, `nocaseglob`), `[[ ... =~ ... ]]`, here-docs, `trap`, `set`, and `shopt`.
- **Process substitution:** `<(cmd)` and `>(cmd)`, backed by per-user named pipes.
- **Jobs:** `&`, `jobs`, `wait`, and `kill`.
- **Interactive use:** Emacs-style line editing, persistent history (`$HISTFILE`, `↑`/`↓`, `Ctrl+R`), Tab completion that quotes paths with spaces, Windows Terminal `OSC 9;9` directory sync, correct cursor movement over CJK and emoji, and suggestions for mistyped commands.
- **44 builtins** (including `mapfile`/`readarray`, `getopts`, `pushd`/`popd`/`dirs`, `read -t`, `printf '%q'`) and **36 utilities** (including `awk`, `timeout`, `date`, `stat`, `base64`, `sha256sum`, `which`, `ln`), each with `--help`.

The full list of builtins, utilities, options, and key bindings is in [docs/reference.md](https://github.com/Haruhiyuki/rawbash/blob/main/docs/reference.md).

## Differences from Bash on Linux and Git Bash

Where Windows and POSIX disagree, rawbash follows Windows.

### Paths and environment

- There are no `/c/...` mount paths. Use relative paths or native ones such as `C:/Users/me` (forward slashes avoid backslash escaping).
- `/tmp` isn't special; it's just `\tmp` on the current drive. Use `mktemp` or `"$TMPDIR"`, which rawbash sets from `TEMP`.
- Redirections understand `/dev/null`, `/dev/stdin`, `/dev/stdout`, `/dev/stderr`, and `/dev/fd/N`. Passing those paths as plain file arguments (`cat /dev/null`) does not work.
- `PATH` entries are separated by `;`, not `:` — for example, `export PATH="$PWD/bin${PATH:+;$PATH}"`.

### Processes

- There's no `Ctrl+Z`, `fg`, or `bg`. Windows has no equivalent of terminal job suspension.
- Background processes end when the shell exits.
- File descriptors 3 and up work inside the shell (`exec 3>file`), but aren't passed on to external programs.
- `<(cmd)` only lives as long as the command that uses it.
- Arguments to `.bat` and `.cmd` files can't contain characters that `cmd.exe` would reinterpret, such as `%`, `^`, `&`, or `|`.

### Line endings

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

For a tour of the internals, see [docs/design.md](https://github.com/Haruhiyuki/rawbash/blob/main/docs/design.md).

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

[MIT](https://github.com/Haruhiyuki/rawbash/blob/main/LICENSE)
