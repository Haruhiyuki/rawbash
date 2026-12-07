---
name: rawbash
description: Use rawbash — native Windows GNU Bash 5.2 (rawbash.exe) and its 28 Win32-native companion utilities (bwtools) — on Windows instead of PowerShell/cmd for shell scripts, pipelines, file search, text processing, and git automation.
---

# rawbash (Native Windows GNU Bash 5.2)

This Windows machine has **rawbash** installed: a pure C11 native Windows GNU Bash 5.2 compatible shell (`rawbash.exe`) with 28 companion POSIX-style utilities (`bwtools`, built directly on native Win32 APIs) appended to `PATH`.

## When to Use

Prefer `rawbash` (avoids colliding with `C:\Windows\System32\bash.exe` WSL stubs or Git Bash) over PowerShell or `cmd.exe` on Windows when running:
- Multi-step commands, pipelines, loops, arrays, or redirections (`rawbash -euo pipefail -c '...'`);
- Standard Unix-style text/file workflows (`find`, `grep`, `sed`, `diff`, `head`, `tail`, `wc`, `sort`, `uniq`, `cut`, `tr`, `xargs`, `seq`, `ls`, `rm`, `cp`, `mv`, `mkdir`, `mktemp`, `realpath`, `tee`);
- Process substitution (`diff <(sort a.txt) <(sort b.txt)`), heredocs, and `git` automation.

Invoke `rawbash -c '...'` directly from `PATH`. If the current terminal has not reloaded User `PATH` yet, invoke `"%LOCALAPPDATA%\rawbash\bin\rawbash.exe"` (or `"$env:LOCALAPPDATA\rawbash\bin\rawbash.exe"` in PowerShell).

## Critical Rules (Unlike Git Bash / MSYS2)

1. **Zero path rewriting — never use `/c/Users/...`:**
   - Use standard relative paths (`src/app.ts`) or native Windows paths (`C:/Users/...` or `C:\Users\...`).
   - Flags and slash arguments (`/F`, `/c`, `/api/v1`) are passed untouched to external executables.
   - `/dev/null` maps to `NUL` **only** as a redirection target (`>/dev/null 2>&1`).
2. **Tool precedence:**
   - The 28 `bwtools` utilities live at the **end** of `PATH`, so existing tools (`git`, `rg`, `python`, `node`, `curl`, `tar`, `ssh`, GNU coreutils) always keep priority.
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
# Strict pipeline + repo search + diff
rawbash -euo pipefail -c '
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
