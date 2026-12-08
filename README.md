# rawbash

English | [简体中文](README.zh-CN.md)

A Bash 5.2–compatible shell for Windows, written from scratch in C11. It runs directly on Win32 — no WSL, Cygwin, or MSYS2 — and ships as a single ~346 KB executable.

An optional companion, `bwtools.exe`, bundles 36 common Unix utilities (`ls`, `grep`, `find`, `awk`, `sed`, `diff`, `sha256sum`, `timeout`, …) into one ~289 KB binary.

```powershell
rawbash -euo pipefail -c 'find src -name "*.c" | xargs grep -n main'
```

## Why rawbash

Bash on Windows usually means either emulating a POSIX system (Git Bash, MSYS2, Cygwin) or running Linux in a VM (WSL). rawbash takes a different route: it speaks Bash, but works with ordinary Windows processes, paths, and files.

- **Paths are left alone.** `/F`, `/c`, and `/api/v1` reach the program exactly as you typed them. There's no `/c/Users/...` mount table, though shell redirections support `/dev/null`, `/dev/stdin`, `/dev/stdout`, `/dev/stderr`, and `/dev/fd/N`. Use `mktemp` or `"${TMPDIR:?}"` for temp files and `;` when appending to `PATH` (`export PATH="$PWD/bin${PATH:+;$PATH}"`).
- **No orphaned processes.** Everything the shell starts runs inside a Job Object, so exiting the shell or cancelling a command takes down the whole process tree.
- **UTF-8 and binary-safe I/O.** Pipes and redirections use raw handles. Output is never mangled by code pages or CRT text mode.
- **Small and self-contained.** Both binaries depend only on system DLLs (`KERNEL32`, `ADVAPI32`, and the UCRT).

It was built with coding agents and automation in mind, and works just as well as an everyday interactive shell.

## Install

```powershell
# With WinGet (installs rawbash + bwtools)
winget install rawbash

# Or with npm (also expands 36 standalone tools, rawbash-mcp, rawbash-upgrade & Agent Skill)
npx @rawbash/cli install
```

Or, without Node.js or WinGet:

```powershell
irm https://raw.githubusercontent.com/Haruhiyuki/rawbash/main/scripts/install.ps1 | iex
```

This installs everything under `%LOCALAPPDATA%\rawbash`, adds it to your user `PATH`, and sets up an agent skill (see below). Open a new terminal and run `rawbash`.

The utilities go at the end of `PATH`, so tools you already have — `git`, `rg`, GNU coreutils — keep taking precedence. Pass `--tools-first` (or set `RAWBASH_TOOLS_PRECEDENCE=before-system32`) when you want POSIX `find`, `sort`, and `timeout` to win over Windows `System32`.

```powershell
npx @rawbash/cli upgrade     # upgrade in place (or run `rawbash-upgrade` / `winget upgrade rawbash`)
npx @rawbash/cli doctor      # check installation and updates
npx @rawbash/cli uninstall   # remove it, including PATH entries
```

Interactive sessions show a one-line update notice when a newer release is cached (zero network overhead inside `bash.exe`; set `RAWBASH_NO_UPDATE_CHECK=1` to disable).

If you'd rather not install anything, grab the zip from [Releases](https://github.com/Haruhiyuki/rawbash/releases) and run `bash.exe` from wherever you unpack it.

> **Why `rawbash` and not `bash`?** Windows ships its own `System32\bash.exe` (the WSL launcher), and it comes earlier in `PATH`. The installer also adds a `bash.exe` next to `rawbash.exe` for scripts that call it by that name.

### For coding agents

The installer writes a short `SKILL.md` to `~/.agents/skills/rawbash/`, plus `.claude`, `.codex`, `.cursor`, or `.gemini` if you have them. It tells agents that rawbash is available and how it differs from Git Bash — mainly that paths are native and background processes end with the shell.

`@rawbash/cli` also includes a zero-dependency stdio MCP server exposing a single `bash` tool (bypassing PowerShell 5.1 quoting and encoding completely, with no background daemon). After installing, point any MCP client to `rawbash-mcp`, or run on demand without installing:

```json
{
  "mcpServers": {
    "rawbash": {
      "command": "rawbash-mcp"
    }
  }
}
```

(Without prior install, use `"command": "npx", "args": ["-y", "@rawbash/cli", "mcp"]`.)

To embed rawbash in your own Agent or Electron app (see [docs/embedding.md](docs/embedding.md)):

```ts
import { exec } from '@rawbash/cli';

const res = await exec('find src -name "*.ts" | sort', {
  cwd: 'C:\\Projects\\my-app',
  toolsPrecedence: 'before-system32',
  timeoutMs: 30_000,
});
```

`exec()` runs with `allowlist` env isolation by default (protecting host API keys), atomic SDK tool caching, streaming callbacks, `AbortSignal` cancellation, and Electron `app.asar.unpacked` support. Low-level `bashPath` and `createShellEnv()` are also exported.

## Benchmarks (Windows 11)

Measured on Windows 11 (`NT 10.0.26300`) with [`benchmarks/bench.ps1`](benchmarks/bench.ps1) (30 iterations each):

| Shell | Startup (`true`, median) | 200-line pipeline (`wc -l`, median) | Binary size |
|---|---:|---:|---:|
| **rawbash** | **6.87 ms** | **23.72 ms** | **346 KB** (+ 289 KB `bwtools`) |
| Git Bash (MSYS2) | 41.55 ms (6.0x slower) | 76.29 ms (3.2x slower) | ~300+ MB install |
| Windows PowerShell 5.1 | 173.05 ms (25.2x slower) | 231.65 ms (9.8x slower) | OS built-in |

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
