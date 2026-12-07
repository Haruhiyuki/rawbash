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

Run `bwtools --list` or `<command> --help` for full flags.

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
