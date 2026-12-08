---
name: rawbash
description: Use rawbash - native Windows GNU Bash 5.2 (rawbash.exe) and its 36 Win32-native companion utilities (bwtools) - on Windows instead of PowerShell/cmd for shell scripts, pipelines, file search, text processing, and git automation.
---

# rawbash (Native Windows GNU Bash 5.2)

This Windows machine has **rawbash** installed: a pure C11 native Windows GNU Bash 5.2 compatible shell (`rawbash.exe`) with 36 companion POSIX-style utilities (`bwtools`, built directly on native Win32 APIs) appended to `PATH`.

## When to Use

Prefer `rawbash` (avoids colliding with `C:\Windows\System32\bash.exe` WSL stubs or Git Bash) over PowerShell or `cmd.exe` on Windows when running:
- Multi-step commands, pipelines, loops, arrays, or redirections (`rawbash -euo pipefail -c '...'`);
- Standard Unix-style text/file workflows (`find`, `grep`, `awk`, `sed`, `diff`, `head`, `tail`, `wc`, `sort`, `uniq`, `cut`, `tr`, `xargs`, `seq`, `ls`, `rm`, `cp`, `mv`, `ln`, `mkdir`, `mktemp`, `realpath`, `stat`, `date`, `base64`, `sha256sum`, `timeout`, `which`, `tee`);
- Process substitution (`diff <(sort a.txt) <(sort b.txt)`), heredocs, and `git` automation.

Invoke `rawbash -c '...'` directly from `PATH`. If the current terminal has not reloaded User `PATH` yet, invoke `"%LOCALAPPDATA%\rawbash\bin\rawbash.exe"` (or `& "$env:LOCALAPPDATA\rawbash\bin\rawbash.exe"` in PowerShell).

## Invoking from Windows PowerShell 5.1

Set both encodings in each PowerShell process before invoking rawbash. PowerShell decodes native stdout using `[Console]::OutputEncoding` and encodes piped stdin using `$OutputEncoding` (ASCII by default in 5.1).

```powershell
[Console]::OutputEncoding = $OutputEncoding = [Text.UTF8Encoding]::new($false)
rawbash -c 'git status --short'

# Quote-heavy single line (double single quotes inside a PS single-quoted string)
'printf ''%s\n'' "a b"' | rawbash -s

# Multi-line script: start the closing delimiter in column 1
@'
name="a b"
printf '%s\n' "$name"
'@ | rawbash -euo pipefail -s
```

Use `-c` for simple commands and a single-quoted string or here-string piped to `-s` for Bash scripts containing nested quotes or `$` expansions. This bypasses PowerShell 5.1's native argument quoting. rawbash parses CRLF script input directly, so no newline conversion or `igncr` is needed.

For scripts that need stdin for data, use a script file. Keep binary pipelines and redirections inside rawbash. When reading UTF-8 files in PowerShell 5.1, use `Get-Content -LiteralPath $path -Encoding UTF8`.

## Critical Rules (Unlike Git Bash / MSYS2)

1. **Zero path rewriting - never use `/c/Users/...`:**
   - Use standard relative paths (`src/app.ts`) or native Windows paths (`C:/Users/...` or `C:\Users\...`).
   - Flags and slash arguments (`/F`, `/c`, `/api/v1`) are passed untouched to external executables.
   - `/dev/null` maps to `NUL` **only** as a redirection target (`>/dev/null 2>&1`).
   - `bwtools` treats `tee /dev/stderr` and `tee /dev/stdout` as file paths. Use Bash redirection `>&2` for stderr and normal stdout for stdout.
2. **Tool precedence (`--tools-first`):**
   - By default, the 36 `bwtools` utilities live at the **end** of `PATH`, so existing tools (`git`, `rg`, `python`, `node`, `curl`, `tar`, `ssh`, GNU coreutils) always keep priority.
   - Windows `System32` ships its own `find.exe`, `sort.exe`, and `timeout.exe` earlier in `PATH`. Pass `rawbash --tools-first -c '...'` (or `--tools=before-system32`, or set `RAWBASH_TOOLS_PRECEDENCE=before-system32`) whenever you want POSIX `find`/`sort`/`timeout` to win over `System32` automatically while still keeping user tools ahead of `bwtools`. Alternatively invoke `bwtools find ...`, `bwtools sort ...`, or `bwtools timeout ...`.
   - Every `bwtools` utility supports `--help` and standard exit codes.
3. **CRLF from Windows CLI tools:**
   - Streams are raw binary by default (`\r` is preserved).
   - When capturing output from native Windows tools (`where`, `cmd`, `powershell`) in `$(...)` or `read`, enable `shopt -s igncr` at the top of the script.
4. **Process-tree cleanup (Job Object):**
   - Background jobs (`server &`, `jobs`, `kill -0`, `wait`) work inside a single `rawbash -c` invocation.
   - Because `rawbash` attaches all descendants to a Windows Job Object with `KILL_ON_JOB_CLOSE`, every child process is automatically terminated when `rawbash` exits. Do not expect background daemons to survive after `rawbash` finishes.
5. **`.bat` / `.cmd` safety boundary:**
   - Batch paths with parentheses (such as `C:\Program Files (x86)\...`) are allowed.
   - Arguments passed to `.bat`/`.cmd` wrappers cannot contain `cmd.exe` metacharacters (`" % ! ^ & | < > ( )`) or control characters (other than horizontal tab `\t`).
6. **Scoped process substitution:**
   - `<(cmd)` and `>(cmd)` are scoped to their enclosing command and backed by per-user Win32 Named Pipes. Do not persist them across commands via `exec 3< <(cmd)`.

## Quick Examples

```bash
# Strict pipeline + POSIX find/sort precedence over Windows System32
rawbash --tools-first -euo pipefail -c '
  find src -name "*.ts" | xargs grep -n "TODO" || true
  diff -u <(sort expected.txt) <(sort actual.txt)
'

# Capturing Windows native tool output cleanly
rawbash -euo pipefail -c '
  shopt -s igncr
  py="$(where python | head -n 1)"
  echo "python=$py"
'

# Scoped background server test (auto-cleaned on exit)
rawbash -euo pipefail -c '
  python -m http.server 18080 >/dev/null 2>&1 &
  pid=$!
  trap "kill $pid 2>/dev/null || true; wait $pid 2>/dev/null || true" EXIT
  sleep 0.5
  curl -fsS http://127.0.0.1:18080/ >/dev/null
'
```
