# How rawbash works

This document walks through the main pieces of rawbash and the Windows-specific decisions behind them. It's aimed at contributors and anyone curious about running Bash semantics on Win32 without a POSIX layer.

## Goals

- Match GNU Bash 5.2 behavior. The differential test suite compares output against real Bash under `LC_ALL=C.UTF-8`.
- Run on Windows 10 1809 and later.
- Depend only on system DLLs: `KERNEL32`, `ADVAPI32`, and the UCRT. In practice this also means no `_Thread_local` (MinGW would pull in `libwinpthread`) and no third-party libraries.
- Keep the shell and the utilities separate. `bash.exe` discovers external utilities through the process `PATH`.

## Script input and tool lookup

The lexer removes an unescaped backslash immediately followed by LF or CRLF in unquoted and double-quoted text, including scripts read by `-s`. The two physical lines join without an extra space. Single quotes preserve the backslash, and spaces after it prevent continuation. This lexical rule leaves ordinary streams and quoted here-document data alone.

The installer appends `tools` to the persistent User `PATH`. At startup rawbash defaults to `before-system32` in its own environment. It moves the tools directory just before the first System32 entry or to the end if absent. An empty or missing `PATH`, a tools path containing the list separator, or System32 itself as the default insertion target leaves the path unchanged. `--tools=off` preserves inherited order.

The SDK computes the child path once, even when the decision is to skip insertion. It removes inherited tools overrides and sends `RAWBASH_TOOLS_PRECEDENCE=off` to prevent a second native pass. An explicit native mode in `exec`'s `env` or `createShellEnv`'s `extraEnv` can re-enable native ordering. Use `includeTools: false` with that override to delegate the entire operation.

## Starting processes

Windows passes a program one command-line string instead of an argument array, and each program parses that string itself. rawbash encodes arguments as the exact inverse of the MSVC/UCRT parser — quoting empty arguments, escaping embedded quotes, and doubling backslashes where needed — so the child sees the same `argv` that Bash would have passed on Linux. Executables are resolved to an absolute path up front, and the 32,767-character limit is checked before launch.

Batch files are the awkward case, because `cmd.exe` re-parses its command line and expands `%VAR%`, `^`, `&`, and friends. rawbash runs them through `cmd.exe /d /v:off /s /c` and refuses arguments containing those characters with a dedicated diagnostic (exit 126), since there's no reliable way to escape them. Paths with parentheses, like `C:\Program Files (x86)\...`, are fine.

On Windows, bare extensionless command lookups (`npm`, `npx`, `codex`) probe `PATHEXT` (`.COM;.EXE;.BAT;.CMD` by default) before falling back to an extensionless shebang file in the same `PATH` directory, so Windows `.cmd` wrappers beat sibling Git Bash shims while preserving left-to-right `PATH` directory order. Explicit paths without an extension (`./mvnw`, `dir/tool`) try the exact file first and only append `PATHEXT` when that exact file does not exist; names that already carry an extension are never suffixed.

Scripts starting with `#!` (strictly at byte 0; a leading UTF-8 BOM is not treated as a shebang) are dispatched to the named interpreter directly, without relying on file associations. On Windows, exact POSIX shell shebangs (`/bin/sh`, `/usr/bin/sh`, `/bin/bash`, `/usr/bin/bash`) and `/usr/bin/env` / `/bin/env` with a single bare `sh` or `bash` program name dispatch directly to the running `rawbash` executable (never WSL `System32\bash.exe`); `/usr/bin/env <prog>` and `/bin/env <prog>` with another single bare program name (such as `node` or `python3`) resolve `<prog>` via the active `PATH` and `PATHEXT`. Ordinary commands and arguments are never rewritten.

## Process trees

Each ordinary top-level shell creates a Job Object with `KILL_ON_JOB_CLOSE` and breakaway disabled. Children are added at creation time through `PROC_THREAD_ATTRIBUTE_JOB_LIST`, so there's no window where a process exists outside the job. When the shell exits — normally or not — the job handle closes and every descendant goes with it.

For persistent apps, invoke `rawbash --launch [--cwd DIR] [--log FILE] -- PROGRAM [ARG ...]` directly. Only this entry point requests a separate temporary job, attached atomically with kill-on-close enabled and no breakaway. After process creation with `CREATE_NO_WINDOW`, rawbash closes the inherited handle copies and thread handle, publishes the PID to stdout first, and only then queries the limits and clears `KILL_ON_JOB_CLOSE`. If publishing the PID or updating the job limits fails, rawbash terminates the job immediately instead of leaving an unreported persistent process. Success releases the job and process handles. Explicit `--log` paths open through the raw file opener without `/dev/null` virtualization. Any enclosing job still applies, including an ordinary shell’s task job, which may close as soon as the nested command returns.

## File descriptors and handle inheritance

Handles are created non-inheritable by default. Each shell context keeps its own reference-counted table of up to 64 file descriptors, and builtins write through that table rather than global `stdout`, which is what lets subshells run on threads.

When launching an external program, rawbash duplicates only the three standard handles as inheritable, lists them explicitly in `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`, and closes the duplicates as soon as `CreateProcessW` returns. Nothing else leaks into the child. Higher descriptors (`exec 3>file`, `cmd >&3`) work within the shell but aren't passed to external programs.

## Subshells, pipelines, and cancellation

Without `fork()`, a subshell is a copy of the shell's state running on a worker thread. Variables and arrays are deep-copied; file descriptors, parsed ASTs, and job references are shared by reference count.

Pipeline stages start concurrently, and the coordinator drops its copies of intermediate pipe ends before waiting so that EOF propagates correctly. `PIPESTATUS` and `pipefail` behave as in Bash.

Threads are never killed with `TerminateThread`. Blocking reads and writes register with a cancellation token and are woken through `CancelSynchronousIo` or an event when the user hits `Ctrl+C`.

Background jobs hold a direct handle to their process, so `kill %1` can't hit an unrelated process that reused the PID. `kill -0` checks liveness with `WaitForSingleObject(h, 0)` rather than `GetExitCodeProcess`, which can't tell a running process from one that exited with code 259.

## Process substitution

On Windows, `<(cmd)` becomes a single-instance named pipe such as `\\.\pipe\rawbash-r-<pid>-<seq>-<random>`. The pipe is created with `FILE_FLAG_FIRST_PIPE_INSTANCE` and `PIPE_REJECT_REMOTE_CLIENTS`, and its DACL grants access only to the current user. The `r`/`w` in the name records direction, so `test -r` and `test -w` give the right answer.

The subshell itself writes to an ordinary anonymous pipe, and a pump thread copies data into the named pipe using overlapped I/O. That keeps overlapped handles away from child processes and lets the pump give up immediately if nobody ever opens the pipe — as in `echo <(true)`.

A substitution lives as long as the command that uses it. `>(cmd)` drains any buffered output before signalling EOF.

## Console and line editing

The interactive loop switches the console between editing mode and normal mode once per prompt, not once per child process. In editing mode it reads raw key events with `ReadConsoleInputW` (handling surrogate pairs, Alt+Numpad input, and ConPTY quirks) and enables VT output. Because `stdout` and `stderr` often share one console buffer, both modes are captured before either is changed, and restored in reverse order.

Prompt escapes like `\w` and `\u` strip control characters, so a directory name can't inject terminal escape sequences.

## Expansion, paths, and environment

Expansion follows Bash's order: braces, tilde, then parameters, arithmetic, and command and process substitution left to right, followed by word splitting, globbing, and quote removal.

The current directory is tracked per shell context rather than through `SetCurrentDirectoryW`, which is process-wide and unsafe with threaded subshells. Long paths are converted to the `\\?\` form automatically. Arguments are otherwise never rewritten. For shell redirection targets only, exact `/dev/null` maps to `NUL`, and on Windows exact `/dev/stdin`, `/dev/stdout`, `/dev/stderr`, and `/dev/fd/N` duplicate the corresponding virtual descriptor from the shell's current FD table (sharing offset and access mode without re-opening or truncating, following GNU Bash 5.2's fallback emulation on systems without `/dev/fd` — note that unlike Linux where `/dev/fd/N` re-opens the file with the redirection mode, `>/dev/fd/3` on Windows duplicates FD 3 like `>&3` and does not expose high FDs to external child processes).

Variable names are case-sensitive inside the shell, as in Bash. On startup, Windows' `Path` is imported as `PATH`, and `HOME` and `TMPDIR` are filled in from `USERPROFILE` and `TEMP`/`TMP` if unset; `bwtools mktemp` honors `TMPDIR` before falling back to `GetTempPathW()`. When building a child's environment block, rawbash removes case-insensitive duplicates and preserves Windows' hidden `=...` entries (such as `=C:` and `=ExitCode`).

All I/O is binary. `\r` is preserved unless you enable `shopt -s igncr`. At top-level script boundaries (`-s` / non-interactive stdin stream start, script files, `source`/`.`, startup profile/rc files, and `-c`), rawbash strips a single leading UTF-8 BOM (`EF BB BF`) once so scripts piped from Windows PowerShell 5.1 or saved with BOM by Windows editors run cleanly, while `eval`, command substitutions, heredocs, `read`, and ordinary data streams stay byte-transparent.

## The utilities

`bwtools.exe` implements 36 commands with familiar Unix interfaces on top of the same platform layer the shell uses. It doesn't link against the shell's parser or runtime.

`bwtools --install <dir>` creates one `.exe` per command, using hard links when possible. It won't overwrite existing files and rolls back if anything fails partway. Unknown options are errors rather than being silently ignored.

## Distribution

Installation lives outside the shell, so `bash.exe` stays free of side effects.

There are two installers that do the same thing:

- `npx @rawbash/cli install`. The binaries ship inside the `@rawbash/win32-x64` package, so nothing is downloaded at install time.
- `scripts/install.ps1`, which fetches the release zip from GitHub and verifies its SHA-256.

Both place files under `%LOCALAPPDATA%\rawbash`:

- `bin\rawbash.exe` and `bin\bwtools.exe`, plus `bin\bash.exe` as a hard link to `rawbash.exe`. The `rawbash` name exists because `System32\bash.exe` (the WSL launcher) is on the system `PATH`, which Windows searches before the user `PATH`.
- `tools\` with the 36 utilities.
- `install-manifest.json`, which records what was installed so `uninstall` can remove it cleanly.

The user `PATH` is edited in the registry directly, preserving `REG_EXPAND_SZ` and any `%VAR%` references. `bin` is prepended and `tools` is appended, so existing tools keep priority.

The agent skill is written to `~/.agents/skills/rawbash/` and to any existing `.claude`, `.codex`, `.cursor`, or `.gemini` directories. Directories for agents you don't use aren't created.

## Testing

On macOS and Linux, the engine and utilities build against `src/pal/host_posix/` and run under AddressSanitizer and UBSan. That covers the base library, parser, expander, line editor, runtime, builtins, and all 36 utilities. When GNU Bash 5 is on `PATH`, 88+ differential tests also run.

On Windows, CI builds with both MSVC and MinGW, runs the same unit tests, and runs `tests/win32/test_win32_e2e.c` for ConPTY, Job Object, named pipe, and NTFS behavior. It also checks that the release binaries import only `KERNEL32`, `ADVAPI32`, and the UCRT.
