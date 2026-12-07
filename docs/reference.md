# Command & Keybinding Reference

## Bash Builtins (`bash.exe` — 38 builtins)

Run `help` or `help <name>` inside `bash` for built-in usage text.

| Category | Builtins |
|---|---|
| Navigation & Lookup | `cd` (`-L`, `-P`, `-`), `pwd` (`-L`, `-P`), `type` (`-a`, `-t`, `-p`, `-P`), `command` (`-p`, `-v`, `-V`), `builtin` |
| I/O | `echo` (`-n`, `-e`, `-E`), `printf` (`-v`), `read` (`-r`, `-n`, `-d`, `-p`, `-a`, `-u`) |
| Variables & Scope | `export` (`-n`, `-p`), `unset` (`-v`, `-f`), `declare` / `typeset` (`-a`, `-A`, `-i`, `-g`, `-p`, `-r`, `-x`), `local`, `readonly` (`-a`, `-A`, `-p`) |
| Control Flow & Jobs | `exit`, `return`, `break`, `continue`, `jobs` (`-l`, `-p`), `wait`, `kill` (`-s`, `-n`, `-l`, `-0`, `-HUP`, `-INT`, `-KILL`, `-TERM`), `shift`, `source`, `.`, `eval`, `exec` |
| Shell Options & Meta | `set` (`-e`, `-u`, `-x`, `-f`, `-C`, `-B`, `-i`, `-o pipefail`, etc.), `shopt`, `alias` (`-p`), `unalias` (`-a`), `trap` (`-l`, `-p`), `history` (`-c`), `help` (`-s`) |
| Conditionals & Logic | `test`, `[`, `true`, `false`, `:` |

### Supported `shopt` Options

`nullglob`, `dotglob`, `globstar`, `nocaseglob`, `nocasematch`, `braceexpand`, `lastpipe`, `cdspell` (interactive only), `igncr` (default off; strips `\r` before `\n` in `$(...)` and newline-delimited `read`).

### Command-Line Options (`bash.exe`)

```text
bash [option ...] [script-file [arg ...]]
bash [option ...] -c command_string [command_name [arg ...]]
```

Supported flags: `-e`, `-u`, `-x`, `-f`, `-C`, `-B`, `-i`, `-s`, `-l`, `-o <opt>`, `+o <opt>`, `--login`, `--norc`, `--noprofile`, `--version`, `--help`, `--`.

---

## Standalone Toolkit (`bwtools.exe` — 28 utilities)

Standard POSIX command-line interfaces implemented directly on native Win32 APIs (no POSIX compatibility layer). Run `bwtools --list` or `<command> --help` for full flags.

| Category | Utilities |
|---|---|
| Filesystem | `ls`, `cp`, `mv`, `rm`, `mkdir`, `rmdir`, `touch`, `mktemp`, `realpath`, `basename`, `dirname` |
| Viewing & Streaming | `cat`, `head`, `tail`, `tee`, `wc`, `seq` |
| Text Processing | `cut`, `sort`, `uniq`, `tr`, `sed`, `diff` |
| Search & Execution | `grep`, `find`, `xargs`, `env`, `sleep` |

Management flags on `bwtools.exe`:

- `bwtools --list` — print all 28 command names
- `bwtools --install <dir>` — create `<cmd>.exe` entries (hard links on same volume, copy fallback)
- `bwtools --version` / `bwtools --help`

---

## Interactive Line-Editor Shortcuts

| Keys | Action |
|---|---|
| `Left` / `Right`, `Ctrl+B` / `Ctrl+F` | Move cursor left / right one character |
| `Home` / `Ctrl+A`, `End` / `Ctrl+E` | Move to start / end of line |
| `Alt+B` / `Ctrl+Left`, `Alt+F` / `Ctrl+Right` | Move backward / forward one word |
| `Backspace` / `Ctrl+H` | Delete character before cursor |
| `Delete` / `Ctrl+D` | Delete character at cursor (`Ctrl+D` on empty line exits) |
| `Ctrl+K` / `Ctrl+U` | Kill to end / start of line |
| `Ctrl+W` | Kill previous whitespace-delimited word |
| `Ctrl+T` | Transpose characters around cursor |
| `Up` / `Down`, `Ctrl+P` / `Ctrl+N` | Navigate history (preserves current draft) |
| `Ctrl+R` | Reverse incremental history search (`Ctrl+R` cycles older matches, `Ctrl+G` / `Esc` cancels) |
| `Tab` / `Tab Tab` | Complete command, `$VAR`/`${VAR}`, or path; double-Tab lists candidates |
| `Ctrl+L` | Clear screen and redraw prompt |
| `Ctrl+C` | Abort current line (`$? = 130`) |

---

## Installer CLI, PowerShell Script & Node.js SDK

### npm CLI (`npx @rawbash/cli <command>`)

```text
npx @rawbash/cli install   [--prefix <dir>] [--from <dir>] [--skill-dir <dir>] [--no-tools] [--no-path] [--no-skill]
npx @rawbash/cli uninstall [--prefix <dir>] [--no-path]
npx @rawbash/cli doctor    [--prefix <dir>]
npx @rawbash/cli path      [--from <dir>]
npx @rawbash/cli skill-path
```

- Default install root: `%LOCALAPPDATA%\rawbash` (`bin\rawbash.exe`, `bin\bash.exe`, `bin\bwtools.exe`, `tools\*.exe`, `install-manifest.json`).
- Invoke `rawbash` directly whenever `C:\Windows\System32\bash.exe` (WSL) is present in Machine `PATH` and shadows `bash`.

### PowerShell Installer (`scripts/install.ps1`)

```powershell
# Remote one-command install (downloads latest GitHub Release & verifies SHA-256)
irm https://raw.githubusercontent.com/Haruhiyuki/rawbash/main/scripts/install.ps1 | iex

# Local / custom options
.\scripts\install.ps1 [-FromDir <dir>] [-Prefix <dir>] [-Version latest|vX.Y.Z] [-SkillDir <dir[]>] [-NoTools] [-NoPath] [-NoSkill] [-Uninstall]
```

### Node.js / TypeScript SDK (`import ... from '@rawbash/cli'`)

| Export | Description |
|---|---|
| `bashPath` / `bwtoolsPath` | Resolved native executable paths from `@rawbash/win32-x64` (or `RAWBASH_BIN_DIR`) |
| `skillPath` | Path to bundled `SKILL.md` |
| `ensureToolsDir(dir?)` | Idempotently expands the 28 `bwtools` hard links into `dir` |
| `createShellEnv(baseEnv?, opts?)` | Returns a child environment with `tools\` appended to the end of `PATH` |
| `install()` / `uninstall()` / `doctor()` | Programmatic equivalents of the CLI commands |
