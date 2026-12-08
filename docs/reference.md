# Reference

## Builtins

`bash.exe` has 44 builtins. Run `help` or `help <name>` in the shell for usage.

| Category | Builtins |
|---|---|
| Navigation & Lookup | `cd` (`-L`, `-P`, `-`), `pwd` (`-L`, `-P`), `pushd`, `popd`, `dirs`, `type` (`-a`, `-t`, `-p`, `-P`), `command` (`-p`, `-v`, `-V`), `builtin` |
| I/O | `echo` (`-n`, `-e`, `-E`), `printf` (`-v`, `%q`), `read` (`-r`, `-n`, `-d`, `-p`, `-a`, `-u`, `-t`), `mapfile`, `readarray` |
| Variables & Scope | `export` (`-n`, `-p`), `unset` (`-v`, `-f`), `declare` / `typeset` (`-a`, `-A`, `-i`, `-g`, `-p`, `-r`, `-x`), `local`, `readonly` (`-a`, `-A`, `-p`) |
| Control Flow & Jobs | `exit`, `return`, `break`, `continue`, `getopts`, `jobs` (`-l`, `-p`), `wait`, `kill` (`-s`, `-n`, `-l`, `-0`, `-HUP`, `-INT`, `-KILL`, `-TERM`), `shift`, `source`, `.`, `eval`, `exec` |
| Shell Options & Meta | `set` (`-e`, `-u`, `-x`, `-f`, `-C`, `-B`, `-i`, `-o pipefail`, etc.), `shopt`, `alias` (`-p`), `unalias` (`-a`), `trap` (`-l`, `-p`), `history` (`-c`), `help` (`-s`) |
| Conditionals & Logic | `test`, `[`, `true`, `false`, `:` |

### `shopt` options

`nullglob`, `dotglob`, `globstar`, `nocaseglob`, `nocasematch`, `braceexpand`, `lastpipe`, `cdspell` (interactive only), and `igncr` (off by default; strips `\r` before `\n` in `$(...)` and `read`).

### Command-line options

```text
bash [option ...] [script-file [arg ...]]
bash [option ...] -c command_string [command_name [arg ...]]
```

Flags: `-e`, `-u`, `-x`, `-f`, `-C`, `-B`, `-i`, `-s`, `-l`, `-o <opt>`, `+o <opt>`, `--login`, `--norc`, `--noprofile`, `--version`, `--help`, `--`.

## Utilities

`bwtools.exe` provides 36 commands. Run `bwtools --list` to see them, or `<command> --help` for options.

| Category | Utilities |
|---|---|
| Filesystem | `ls`, `cp`, `mv`, `rm`, `ln`, `mkdir`, `rmdir`, `touch`, `mktemp`, `realpath`, `stat`, `basename`, `dirname` |
| Viewing & Streaming | `cat`, `head`, `tail`, `tee`, `wc`, `seq`, `date`, `base64`, `sha256sum` |
| Text Processing | `awk`, `cut`, `sort`, `uniq`, `tr`, `sed`, `diff` |
| Search & Execution | `grep`, `find`, `xargs`, `env`, `sleep`, `timeout`, `which` |

Other `bwtools` options:

- `bwtools --list` prints all command names.
- `bwtools --install <dir>` creates a `<command>.exe` for each one, using hard links where possible.
- `bwtools --version`, `bwtools --help`.

## Key bindings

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

## Installer

### npm

```text
npx @rawbash/cli install   [--prefix <dir>] [--from <dir>] [--skill-dir <dir>] [--no-tools] [--no-path] [--no-skill]
npx @rawbash/cli upgrade   [--prefix <dir>] [--from <dir>] [--version <vX.Y.Z|latest>] [--check] [--force]
npx @rawbash/cli uninstall [--prefix <dir>] [--no-path]
npx @rawbash/cli doctor    [--prefix <dir>] [--offline]
npx @rawbash/cli mcp       [--cwd <dir>] [--from <dir>]
npx @rawbash/cli path      [--from <dir>]
npx @rawbash/cli skill-path
```

The default location is `%LOCALAPPDATA%\rawbash`. Installed users can also run `rawbash-upgrade` (with `--check` or `--force`) directly, or `winget upgrade rawbash` if installed via WinGet. Set `RAWBASH_NO_UPDATE_CHECK=1` to silence interactive update hints.

### PowerShell

```powershell
# Install the latest release
irm https://raw.githubusercontent.com/Haruhiyuki/rawbash/main/scripts/install.ps1 | iex

# From a checkout, with options
.\scripts\install.ps1 [-FromDir <dir>] [-Prefix <dir>] [-Version latest|vX.Y.Z] [-SkillDir <dir>] [-NoTools] [-NoPath] [-NoSkill] [-Upgrade] [-CheckUpdate] [-Force] [-Uninstall]
```

### Node.js API

```ts
import { bashPath, createShellEnv } from '@rawbash/cli';
```

| Export | Description |
|---|---|
| `bashPath`, `bwtoolsPath` | Paths to the bundled executables. Override with `RAWBASH_BIN_DIR`. |
| `skillPath` | Path to the bundled `SKILL.md`. |
| `ensureToolsDir(dir?)` | Sets up the 28 utilities in `dir` if they aren't there yet. |
| `createShellEnv(env?, opts?)` | Returns a copy of `env` with the utilities appended to `PATH`. |
| `install()`, `uninstall()`, `doctor()` | Same as the CLI commands. |
