---
name: rawbash
description: Use rawbash - native Windows GNU Bash 5.2 (rawbash.exe) and its 36 Win32-native companion utilities (bwtools) - on Windows instead of PowerShell/cmd for shell scripts, pipelines, file search, text processing, and git automation. If a rawbash MCP `bash` tool is already connected, call that tool directly.
---

# rawbash (Native Windows GNU Bash 5.2)

This Windows machine has **rawbash** installed: a pure C11 native Windows GNU Bash 5.2 compatible shell (`rawbash.exe`) with 36 companion POSIX-style utilities (`bwtools`, built directly on native Win32 APIs) appended to the Windows User `PATH`.

## When to Use

Prefer `rawbash` (avoids colliding with `C:\Windows\System32\bash.exe` WSL stubs or Git Bash) over PowerShell or `cmd.exe` on Windows when running:
- Multi-step commands, pipelines, loops, arrays, or redirections (`rawbash -euo pipefail -c '...'`);
- Standard Unix-style text/file workflows (`find`, `grep`, `awk`, `sed`, `diff`, `head`, `tail`, `wc`, `sort`, `uniq`, `cut`, `tr`, `xargs`, `seq`, `ls`, `rm`, `cp`, `mv`, `ln`, `mkdir`, `mktemp`, `realpath`, `stat`, `date`, `base64`, `sha256sum`, `timeout`, `which`, `tee`);
- Process substitution (`diff <(sort a.txt) <(sort b.txt)`), heredocs, and `git` automation.

If a rawbash MCP `bash` tool is connected, send Bash scripts to it directly and skip the PowerShell section below. Otherwise invoke `rawbash -c '...'` directly from `PATH`. If the current terminal has not reloaded User `PATH` yet, invoke `"%LOCALAPPDATA%\rawbash\bin\rawbash.exe"` (or `& "$env:LOCALAPPDATA\rawbash\bin\rawbash.exe"` in PowerShell).

## Invoking from Windows PowerShell 5.1

Prefer this invocation order on Windows:
1. **Connected rawbash MCP `bash` tool** (zero PowerShell quoting layer; configure with `npx @rawbash/cli mcp`).
2. **PowerShell single-quoted here-string piped to `rawbash -s`** — use this whenever the script contains double quotes, spaces in arguments, regex alternation (`|`), `$` expansions, or multiple lines. PowerShell 5.1 strips/mangles inner double quotes when passing arguments to native `.exe` processes via `-c` (e.g. `rawbash -c 'grep -E "a|b" f'` becomes `grep -E a|b f` and breaks).
3. **`rawbash -c '...'`** — only for simple commands with no nested double quotes (e.g. `rawbash -c 'git status --short'`).
4. **Script file** (`rawbash path/to/script.sh`) — when the script itself needs an independent `stdin`.

Set both encodings in each PowerShell process before invoking rawbash so UTF-8 stdout/stdin are not downgraded to the OEM/ASCII codepage. `rawbash` automatically strips a single leading UTF-8 BOM (`EF BB BF`) at top-level script boundaries (`-s`/stdin, script files, `source`/`.`, startup files, and `-c`), so PowerShell 5.1 pipelines run cleanly even if the host emits a BOM (ordinary data streams, `read`, heredocs, `eval`, and `#!` shebang detection remain byte-transparent):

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

`rawbash -s` supports backslash continuations with both LF and CRLF. Put the backslash immediately before the newline, outside single quotes. `rawbash` parses CRLF script input directly, so no newline conversion or `igncr` is needed for the script text itself. When using `rawbash -s`, avoid running a fileless `grep` or bare `read` unexpectedly (they read from the same stdin stream). Keep binary pipelines and redirections inside rawbash. When reading UTF-8 files in PowerShell 5.1, use `Get-Content -LiteralPath $path -Encoding UTF8`.

## Critical Rules (Unlike Git Bash / MSYS2)

1. **Windows process lifetime.** Ordinary rawbash, SDK and MCP commands use Job Objects with `KILL_ON_JOB_CLOSE`. GUI apps and services die when the job closes. Backgrounding with `&`, using `nohup` or redirecting output cannot prevent cleanup.
   - For a GUI or service explicitly intended to survive, invoke `rawbash --launch [--cwd DIR] [--log FILE] -- <program> [args...]` or PowerShell `Start-Process` directly outside the managed command. Nested launches remain in the outer job.
   - Record the returned PID and plan shutdown. Never use persistent launch to bypass agent timeouts. Keep temporary servers within one shell invocation.
2. **Zero path rewriting & Windows path quoting:**
   - **Never use `/c/Users/...`** (Git Bash mount paths do not exist; `/c/...` resolves to `<current-drive>:\c\...`).
   - Use relative paths (`src/app.ts`) or native Windows paths. For hand-typed drive paths, prefer forward slashes (`C:/Users/...`) or single-quoted backslashes (`'C:\Users\...'`) so Bash does not treat `\` as an escape character.
   - Passing path values through variables works safely as-is (`p=$(mktemp) || exit 1; cat "$p"` — expanded backslashes are not re-parsed as Bash escapes). When printing a path to paste back as Bash source, format it with `printf '%q\n' "$p"`.
   - Flags and slash arguments (`/F`, `/c`, `/api/v1`) are passed untouched to external executables.
3. **Temporary files (do not hardcode `/tmp/...`):**
   - `/tmp` is not virtualized (it resolves to `<current-drive>:\tmp`). Always create temporary files/directories via `mktemp` or `"${TMPDIR:?}"`:
     - `d=$(mktemp -d) || exit 1` then use `"$d/out.txt"`;
     - or `d=$(mktemp -d -p "${TMPDIR:?}") || exit 1` (`rawbash` initializes and exports `TMPDIR` from `TEMP`/`TMP`, and `bwtools mktemp` honors `TMPDIR`).
4. **Device paths (`/dev/null`, `/dev/std*`, `/dev/fd/N`):**
   - Shell **redirections** support `/dev/null` (maps to `NUL`), `/dev/stdin`, `/dev/stdout`, `/dev/stderr`, and `/dev/fd/N` (duplicates the shell's current virtual descriptor, e.g. `>/dev/null 2>&1`, `echo err >/dev/stderr`, `exec 3>out; cmd >/dev/fd/3`).
   - Ordinary command **file operands** (such as `cat /dev/null`, `diff /dev/null a.txt`, `tee /dev/stderr`) are **not** virtualized. Use Shell redirections instead:
     - Empty input: `cat </dev/null`, `grep x - </dev/null`, `diff -u - a.txt </dev/null`;
     - Stderr only: `>&2`; both stdout and stderr: `producer | tee >(cat >&2)`.
5. **`PATH` separator is `;` (not `:`):**
   - Append or prepend directories with `;`, avoiding empty segments when `PATH` is unset:
     - `export PATH="$PWD/bin${PATH:+;$PATH}"`
     - Cross-platform scripts: `case $OSTYPE in mswin) sep=';' ;; *) sep=':' ;; esac; export PATH="$PWD/bin${PATH:+$sep$PATH}"`
6. **Tool precedence (`--tools-first`):**
   - Native rawbash, SDK and MCP default to `before-system32`. POSIX `find`, `sort` and `timeout` win over System32 while earlier PATH entries keep priority.
   - `--tools-first` explicitly selects the default. Use `rawbash --tools=off` or MCP `--tools-precedence off` to preserve inherited order. Both accept `RAWBASH_TOOLS_PRECEDENCE=off`.
   - Every `bwtools` utility supports `--help` and standard exit codes.
7. **CRLF from Windows CLI tools:**
   - Streams are raw binary by default (`\r` is preserved).
   - When capturing output from native Windows tools (`where`, `cmd`, `powershell`) in `$(...)` or `read`, enable `shopt -s igncr` at the top of the script.
8. **`.bat` / `.cmd` safety boundary & POSIX shebang scripts:**
   - Bare commands (`npm`, `npx`, global CLIs) prefer sibling Windows `PATHEXT` entries (`.exe`/`.cmd`) over extensionless POSIX shims in the same directory; standalone scripts (`./build.sh`, git hooks) with `#!/bin/sh`, `#!/bin/bash`, or `#!/usr/bin/env <prog>` (single program name, e.g. `bash`, `node`, `python3`) run directly.
   - Batch paths with parentheses (such as `C:\Program Files (x86)\...`) are allowed.
   - Arguments passed to `.bat`/`.cmd` wrappers cannot contain literal `cmd.exe` metacharacters (`" % ! ^ & | < > ( )`) or control characters (other than horizontal tab `\t`). Note that Bash-level quoting (`npm test -- --grep "foo bar"`) strips the quotes before spawn and passes cleanly; if you must pass literal quotes or metacharacters to a Node CLI, invoke `node <entry.js> ...` directly.
9. **Scoped process substitution:**
   - `<(cmd)` and `>(cmd)` are scoped to their enclosing command and backed by per-user Win32 Named Pipes. Do not persist them across commands via `exec 3< <(cmd)`.
10. **Searching codebases with `bwtools grep`:**
   - `bwtools grep` detects binary files (NUL bytes) by default and prints `grep: <path>: binary file matches` to stderr instead of dumping raw binary bytes. Use `-I` (skip binary files), `-a` (force text), `--exclude-dir=.git`, `--include='*.rs'`, `-A`/`-B`/`-C`, `-f`, and `-s` as in GNU grep. Exit status `1` means no matches (not an error); `2` means an error.
   - If `shopt -s nullglob` is enabled, an unmatched glob disappears — guard `grep` with an array check (`files=(src/*.rs); ((${#files[@]})) && grep -n -e pat -- "${files[@]}"`) or prefer `grep -rnI --include='*.rs' -e pat src`, otherwise a fileless `grep` will read from `stdin`.

## Quick Examples

Run directly inside the rawbash MCP `bash` tool, or pipe from PowerShell 5.1 with `@' ... '@ | rawbash -euo pipefail -s`:

```bash
# Recursive code search skipping binaries and build/VCS dirs
bwtools grep -rnI -E --exclude-dir=.git --exclude-dir=target --include='*.rs' -C 2 -e 'foo|bar' crates || true

# Strict pipeline + POSIX find/sort precedence over Windows System32
find src -name "*.ts" | xargs grep -n "TODO" || true
diff -u <(sort expected.txt) <(sort actual.txt)

# Safe temp workspace + redirection FD aliases + PATH update
d=$(mktemp -d) || exit 1
cleanup() { rm -rf -- "$d"; }
trap cleanup EXIT
printf "hello\n" > "$d/out.txt"
diff -u - "$d/out.txt" </dev/null || true
echo "diagnostic" >/dev/stderr
export PATH="$PWD/bin${PATH:+;$PATH}"

# Capturing Windows native tool output cleanly
shopt -s igncr
py="$(where python | head -n 1)"
echo "python=$py"

# Scoped background server test (auto-cleaned on exit)
python -m http.server 18080 >/dev/null 2>&1 &
pid=$!
trap "kill $pid 2>/dev/null || true; wait $pid 2>/dev/null || true" EXIT
sleep 0.5
curl -fsS http://127.0.0.1:18080/ >/dev/null
```
