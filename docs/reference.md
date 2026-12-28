# Reference

## Persistent launch

```text
rawbash --launch [--cwd DIR] [--log FILE] [--tools-first | --tools=MODE] [--] PROGRAM [ARG ...]
```

Run directly from PowerShell for a GUI or service. Outer Windows jobs still control descendants, including nested launches from ordinary shell, SDK or MCP commands. Shell flags are invalid. Options stop at PROGRAM and subsequent arguments pass through unchanged. Both `--cwd=DIR` and `--log=FILE` work. Relative program and log paths use the selected working directory. Standard input reads EOF. Output and errors go to NUL by default or append to FILE opened as an ordinary filesystem path (never virtualized via `/dev/null`).

Success publishes the initial PID to stdout before committing persistence and exits 0 without waiting for readiness; if writing the PID fails (for example, closed stdout or a broken pipe), the temporary launch job is terminated and rawbash exits non-zero. A launcher may exit before its descendants. Arrange shutdown separately. Exit codes are 2 for usage, 127 for missing programs, 126 for denied execution, directories or unsafe batch arguments, and 1 for setup or publication failures.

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
rawbash --launch [--cwd DIR] [--log FILE] [--tools-first | --tools=MODE] [--] PROGRAM [ARG ...]
```

Flags: `-e`, `-u`, `-x`, `-f`, `-C`, `-B`, `-i`, `-s`, `-l`, `-o <opt>`, `+o <opt>`, `--login`, `--norc`, `--noprofile`, `--launch`, `--cwd <dir>`, `--log <file>`, `--tools-first`, `--tools=<off|before-system32|prepend>`, `--version`, `--help`, `--`.

Tool precedence options (default `before-system32`):
- `--tools-first` / `--tools=before-system32`: inserts the sibling `tools` directory (or `RAWBASH_TOOLS_DIR`) immediately before `System32` in `PATH` so POSIX `find`, `sort`, and `timeout` win over Windows `System32` while keeping earlier user tools intact.
- `--tools=prepend`: places `tools` at the front of `PATH`.
- `--tools=off`: disables automatic `PATH` reordering (overrides `RAWBASH_TOOLS_PRECEDENCE`).
- Environment variables: `RAWBASH_TOOLS_PRECEDENCE` (`off` | `before-system32` (default) | `prepend`), `RAWBASH_TOOLS_DIR` (explicit tools directory override).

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
npx @rawbash/cli mcp       [--cwd <dir>] [--from <dir>] [--tools-first] [--tools-precedence <append|before-system32|prepend|off>] [--max-concurrent <n>]
npx @rawbash/cli path      [--from <dir>]
npx @rawbash/cli skill-path
```

The default location is `%LOCALAPPDATA%\rawbash`. Installed users can also run `rawbash-upgrade` (with `--check` or `--force`) directly. Set `RAWBASH_NO_UPDATE_CHECK=1` to silence interactive update hints.

### PowerShell

```powershell
# Install the latest release
irm https://raw.githubusercontent.com/Haruhiyuki/rawbash/main/scripts/install.ps1 | iex

# From a checkout, with options
.\scripts\install.ps1 [-FromDir <dir>] [-Prefix <dir>] [-Version latest|vX.Y.Z] [-SkillDir <dir>] [-NoTools] [-NoPath] [-NoSkill] [-Upgrade] [-CheckUpdate] [-Force] [-Uninstall]
```

### Node.js API

```ts
import { exec, bashPath, createShellEnv } from '@rawbash/cli';
```

| Export | Description |
|---|---|
| `exec(cmd, opts?)` | High-level async execution with timeout, `AbortSignal`, streaming callbacks, shared byte cap, `allowlist` env isolation (default), and `toolsPrecedence` (default `before-system32`). |
| `bashPath`, `bwtoolsPath` | Paths to the bundled executables (auto-rewrites Electron `app.asar` to `app.asar.unpacked`). Override with `RAWBASH_BIN_DIR`. |
| `skillPath`, `tryResolveSkillPath()` | Lazy path to the bundled `SKILL.md` (`null` if stripped by a bundler). |
| `ensureToolsDir(dir?)`, `ensureToolsDirAsync(dir?)` | Atomically expands the 36 utilities into a content-hashed SDK cache (never deletes caller-owned non-empty directories). |
| `DEFAULT_TOOLS_PRECEDENCE` | `before-system32` for SDK and MCP. MCP accepts `--tools-precedence off` or `RAWBASH_TOOLS_PRECEDENCE=off` to skip insertion. |
| `createShellEnv(env?, opts?)` | Returns a filtered/reordered copy of `env` supporting `toolsPrecedence` (`append` \| `before-system32` \| `prepend`) and `envPolicy` (`inherit` \| `allowlist`). |
| `reorderPathForTools()`, `filterEnv()` | Low-level `PATH` precedence and case-insensitive env isolation helpers. |
| `startMcpServer(opts?)` | Starts the zero-dependency stdio MCP server programmatically. |
| `install()`, `upgrade()`, `uninstall()`, `doctor()` | Same as the CLI commands. |

See [docs/embedding.md](embedding.md) for full Agent SDK, Electron `asarUnpack`, and MCP integration examples.
