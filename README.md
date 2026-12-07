# rawbash

English | [简体中文](README.zh-CN.md)

A Bash 5.2–compatible shell for Windows, written from scratch in C11. It runs directly on Win32 — no WSL, Cygwin, or MSYS2 — and ships as a single ~320 KB executable.

An optional companion, `bwtools.exe`, bundles 28 common Unix utilities (`ls`, `grep`, `find`, `sed`, `diff`, …) into one ~220 KB binary.

```powershell
rawbash -euo pipefail -c 'find src -name "*.c" | xargs grep -n main'
```

## Why rawbash

Bash on Windows usually means either emulating a POSIX system (Git Bash, MSYS2, Cygwin) or running Linux in a VM (WSL). rawbash takes a different route: it speaks Bash, but works with ordinary Windows processes, paths, and files.

- **Paths are left alone.** `/F`, `/c`, and `/api/v1` reach the program exactly as you typed them. There's no `/c/Users/...` mount table, though `>/dev/null` still works.
- **No orphaned processes.** Everything the shell starts runs inside a Job Object, so exiting the shell or cancelling a command takes down the whole process tree.
- **UTF-8 and binary-safe I/O.** Pipes and redirections use raw handles. Output is never mangled by code pages or CRT text mode.
- **Small and self-contained.** Both binaries depend only on system DLLs (`KERNEL32`, `ADVAPI32`, and the UCRT).

It was built with coding agents and automation in mind, and works just as well as an everyday interactive shell.

## Install

```powershell
npx @rawbash/cli install
```

Or, without Node.js:

```powershell
irm https://raw.githubusercontent.com/Haruhiyuki/rawbash/main/scripts/install.ps1 | iex
```

This installs everything under `%LOCALAPPDATA%\rawbash`, adds it to your user `PATH`, and sets up an agent skill (see below). Open a new terminal and run `rawbash`.

The utilities go at the end of `PATH`, so tools you already have — `git`, `rg`, GNU coreutils — keep taking precedence.

```powershell
npx @rawbash/cli doctor      # check the installation
npx @rawbash/cli uninstall   # remove it, including PATH entries
```

If you'd rather not install anything, grab the zip from [Releases](https://github.com/Haruhiyuki/rawbash/releases) and run `bash.exe` from wherever you unpack it.

> **Why `rawbash` and not `bash`?** Windows ships its own `System32\bash.exe` (the WSL launcher), and it comes earlier in `PATH`. The installer also adds a `bash.exe` next to `rawbash.exe` for scripts that call it by that name.

### For coding agents

The installer writes a short `SKILL.md` to `~/.agents/skills/rawbash/`, plus `.claude`, `.codex`, `.cursor`, or `.gemini` if you have them. It tells agents that rawbash is available and how it differs from Git Bash — mainly that paths are native and background processes end with the shell.

To embed rawbash in your own harness:

```ts
import { spawn } from 'node:child_process';
import { bashPath, createShellEnv } from '@rawbash/cli';

spawn(bashPath!, ['-c', 'ls -la && git status'], { env: createShellEnv(), stdio: 'inherit' });
```

`createShellEnv()` puts the utilities on the child process's `PATH` without touching the system environment.

## What's supported

- **Language:** pipelines with `PIPESTATUS` and `pipefail`, compound commands, functions, indexed and associative arrays, parameter expansion, arithmetic, brace expansion, globbing (`globstar`, `nullglob`, `dotglob`, `nocaseglob`), `[[ ... =~ ... ]]`, here-docs, `trap`, `set`, and `shopt`.
- **Process substitution:** `<(cmd)` and `>(cmd)`, backed by per-user named pipes.
- **Jobs:** `&`, `jobs`, `wait`, and `kill`.
- **Interactive use:** Emacs-style line editing, `Ctrl+R` history search, Tab completion (case-insensitive for paths), correct cursor movement over CJK and emoji, and suggestions for mistyped commands.
- **38 builtins** and **28 utilities**, each with `--help`.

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

If GNU Bash 5 is on your `PATH`, the test suite also runs 82 differential tests that compare rawbash's output with real Bash. macOS ships Bash 3.2, so run `brew install bash` first.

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
tools/bwtools/ The 28 utilities
packages/      npm packages (@rawbash/cli, @rawbash/win32-x64)
scripts/       PowerShell installer
skills/        Agent skill
tests/         Unit, differential, and Windows end-to-end tests
```

## License

[MIT](LICENSE)
