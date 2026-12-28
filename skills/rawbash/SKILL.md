---
name: rawbash
description: Use rawbash - native Windows GNU Bash 5.2 (rawbash.exe) and its 36 Win32-native companion utilities (bwtools) - on Windows instead of PowerShell/cmd for shell scripts, pipelines, file search, text processing, and git automation. If a rawbash MCP `bash` tool is already connected, call that tool directly.
---

# rawbash (Native Windows GNU Bash 5.2)

Native C11 Windows GNU Bash 5.2 (`rawbash.exe`) + 36 Win32 POSIX utilities (`bwtools`: `find`, `grep`, `awk`, `sed`, `diff`, `head`, `tail`, `wc`, `sort`, `uniq`, `cut`, `tr`, `xargs`, `seq`, `ls`, `rm`, `cp`, `mv`, `ln`, `mkdir`, `mktemp`, `realpath`, `stat`, `date`, `base64`, `sha256sum`, `timeout`, `which`, `tee`, etc.). Prefer `rawbash` over PowerShell/cmd for pipelines, text/file workflows, process substitution, heredocs, and git automation.

## Invocation Order on Windows

1. **Connected rawbash MCP `bash` tool** — send Bash scripts directly and skip PowerShell entirely.
2. **PowerShell 5.1 single-quoted here-string piped to `rawbash -s`** — use whenever a script has double quotes, spaces, regex `|`, `$` expansions, or multiple lines (PowerShell 5.1 strips inner double quotes passed via `-c`).
3. **`rawbash -c '...'`** — only for simple single-line commands with no nested double quotes (e.g. `rawbash -c 'git status --short'`).
4. **`rawbash path/to/script.sh`** — when the script needs an independent `stdin`.

If User `PATH` has not reloaded yet, invoke `& "$env:LOCALAPPDATA\rawbash\bin\rawbash.exe"`. In PowerShell 5.1, set UTF-8 encodings once per process (top-level script boundaries automatically strip a single leading UTF-8 BOM, and both LF and CRLF `\` line continuations work directly without `igncr`):

```powershell
[Console]::OutputEncoding = $OutputEncoding = [Text.UTF8Encoding]::new($false)
rawbash -c 'git status --short'

@'
name="a b"
printf '%s\n' \
  "$name"
'@ | rawbash -euo pipefail -s
```

When using `rawbash -s`, avoid fileless `grep` or bare `read` (they share `stdin`). Keep binary pipelines inside `rawbash`.

## Critical Rules (Unlike Git Bash / MSYS2)

1. **Windows process lifetime (read before launching GUIs/services):**
   - Ordinary `rawbash`, SDK, and MCP calls run inside Windows Job Objects with `KILL_ON_JOB_CLOSE`. Backgrounding with `&`, `nohup`, or redirecting output cannot keep a child alive after exit.
   - For a GUI app or persistent service explicitly meant to outlive the command, run `rawbash --launch [--cwd DIR] [--log FILE] -- <program> [args...]` (prints PID and returns immediately; `--log` opens an ordinary filesystem path) or PowerShell `Start-Process` directly outside managed commands. Nested `--launch` inside ordinary `rawbash` stays bound by the outer job.
   - Record the returned PID to stop it later; never use `--launch` to bypass agent timeouts. Keep temporary test servers scoped within one shell invocation.
2. **Zero path rewriting & Windows paths:**
   - Never use `/c/Users/...` (resolves to `<drive>:\c\...`). Use relative paths, forward-slash drive paths (`C:/Users/...`), or single-quoted backslashes (`'C:\Users\...'`). Flags/URLs (`/F`, `/c`, `/api/v1`) pass untouched.
   - Path values stored in variables (`p=$(mktemp)`) work safely without re-escaping; use `printf '%q\n' "$p"` when emitting reusable Bash source.
3. **Temp files:** `/tmp` is not virtualized (`<drive>:\tmp`). Always use `mktemp` or `"${TMPDIR:?}"` (`rawbash` initializes `TMPDIR` from `TEMP`/`TMP`, honored by `mktemp`).
4. **Device paths:** `/dev/null`, `/dev/stdin`, `/dev/stdout`, `/dev/stderr`, and `/dev/fd/N` work **only in shell redirections** (`>/dev/null 2>&1`, `cat </dev/null`, `diff -u - a.txt </dev/null`, `>&2`), never as file operands (`cat /dev/null`, `tee /dev/stderr`).
5. **`PATH` separator is `;`:** `export PATH="$PWD/bin${PATH:+;$PATH}"` (or check `$OSTYPE == mswin` in cross-platform scripts).
6. **Tool precedence:** Native `rawbash`, SDK, and MCP default to `before-system32`, so POSIX `find`, `sort`, and `timeout` beat `System32` while earlier `PATH` tools (`git`, `rg`, `node`, `python`) keep priority. Use `--tools=off` (MCP `--tools-precedence off`, or `RAWBASH_TOOLS_PRECEDENCE=off`) to preserve inherited order. Every `bwtools` command supports `--help`.
7. **Windows CLI `\r\n` output:** Streams are raw binary (`\r` preserved). Enable `shopt -s igncr` when capturing native Windows tool output (`where`, `cmd`, `powershell`) with `$(...)` or `read`.
8. **`.bat`/`.cmd` & shebangs:** Bare commands (`npm`, `npx`) prefer sibling `PATHEXT` wrappers (`.exe`/`.cmd`) over extensionless shims; standalone `#!/bin/sh`, `#!/bin/bash`, and `#!/usr/bin/env <prog>` scripts run directly. Arguments to `.bat`/`.cmd` cannot contain literal `cmd.exe` metacharacters (`" % ! ^ & | < > ( )`) or control chars other than `\t` (Bash quoting strips quotes before spawn; invoke `node <entry.js>` if literal metacharacters are needed).
9. **Process substitution:** `<(cmd)` and `>(cmd)` use per-user Named Pipes scoped to the enclosing command; do not persist via `exec 3< <(cmd)`.
10. **`grep` binary handling & `nullglob`:** `grep` detects NUL bytes by default (`binary file matches`); use `-I` (skip binary), `-a` (force text), `--exclude-dir=.git`, `--include='*.rs'`, `-A`/`-B`/`-C`, `-f`, `-s` (exit `1` = no match, `2` = error). With `shopt -s nullglob`, guard globs (`files=(src/*.rs); ((${#files[@]})) && grep -n -e pat -- "${files[@]}"`) so a fileless `grep` does not read `stdin`.

## Quick Examples

Run directly inside the rawbash MCP `bash` tool, or pipe from PowerShell 5.1 with `@' ... '@ | rawbash -euo pipefail -s`:

```bash
# Recursive code search + POSIX find/sort pipeline
grep -rnI -E --exclude-dir=.git --exclude-dir=target --include='*.rs' -C 2 -e 'foo|bar' src || true
find src -name "*.ts" | sort | xargs grep -n "TODO" || true

# Safe temp workspace + redirection device paths + PATH update
d=$(mktemp -d) || exit 1
trap 'rm -rf -- "$d"' EXIT
printf "hello\n" > "$d/out.txt"
diff -u - "$d/out.txt" </dev/null || true
export PATH="$PWD/bin${PATH:+;$PATH}"

# Capture native Windows CLI output cleanly
shopt -s igncr
py="$(where python | head -n 1)"

# Scoped temporary server (auto-cleaned on exit)
python -m http.server 18080 >/dev/null 2>&1 &
pid=$!
trap 'kill "$pid" 2>/dev/null || true; wait "$pid" 2>/dev/null || true' EXIT
sleep 0.5 && curl -fsS http://127.0.0.1:18080/ >/dev/null
```

For a GUI app or persistent service that must survive after the command exits (run directly from PowerShell, not nested inside ordinary `rawbash`):

```powershell
rawbash --launch --cwd D:\app --log server.log -- python -m http.server 8080
```
