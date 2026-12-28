# Embedding rawbash in Agent Applications

This guide covers embedding **rawbash** inside Node.js, TypeScript, Electron, desktop coding agents, and MCP hosts on Windows without relying on WSL, Git Bash, or PowerShell quoting.

## 1. Quick Start (`exec`)

Install the CLI/SDK package (it pulls `@rawbash/win32-x64` automatically via `optionalDependencies` on Windows x64):

```bash
npm install @rawbash/cli
```

Run stateless commands with timeout, cancellation, streaming, secret isolation (`allowlist` by default), and POSIX-first tool precedence:

```ts
import { exec } from '@rawbash/cli';

const controller = new AbortController();

const result = await exec('find src -name "*.ts" | sort | head -n 20', {
  cwd: 'C:\\Projects\\my-app',
  toolsPrecedence: 'before-system32', // POSIX find/sort/timeout win over System32
  envPolicy: 'allowlist',             // default: strips API keys / tokens from child env
  allowEnv: ['HTTP_PROXY', 'HTTPS_PROXY'],
  env: { NODE_ENV: 'test' },          // explicit overrides always pass through
  timeoutMs: 30_000,
  maxOutputBytes: 512 * 1024,         // shared budget across stdout + stderr + callbacks
  signal: controller.signal,
  onStdout: (chunk) => process.stdout.write(chunk),
  onStderr: (chunk) => process.stderr.write(chunk),
});

console.log({
  exitCode: result.exitCode,   // number on normal exit, null when killed by timeout/cancel
  timedOut: result.timedOut,
  cancelled: result.cancelled,
  truncated: result.truncated,
  durationMs: result.durationMs,
});
```

### Completion & Error Contract

- **Spawn / configuration errors reject the Promise** (for example, nonexistent `cwd`, invalid `toolsPrecedence`/`envPolicy`, or an explicit `bashPath` that does not exist — `exec()` never silently falls back to `PATH`).
- **Normal non-zero exits resolve** with `exitCode` set to the exact exit status (`0`–`255`). A script that runs `exit 124` or `exit 130` resolves with `{ exitCode: 124, timedOut: false, cancelled: false }`.
- **Timeouts and `AbortSignal` cancellations** terminate the entire process tree (via rawbash's atomic Windows Job Object / POSIX process group), wait for root process exit and pipe drain (bounded by `cleanupTimeoutMs`, default `3000` ms), and resolve with `exitCode: null` plus `timedOut: true` or `cancelled: true`.
- **Already-aborted `AbortSignal`** resolves immediately with `{ cancelled: true, exitCode: null }` without spawning any process.
- **Shared byte budget**: `maxOutputBytes` caps total bytes across `stdout` + `stderr` AND gates `onStdout` / `onStderr` callbacks, preventing runaway commands from exhausting host memory.

## 2. Preferring `bwtools` Over Windows `System32` (`find`, `sort`, `timeout`)

The installer appends `tools` to the Windows User `PATH`. Native rawbash, the SDK and MCP default to `before-system32` for the child process. Earlier directories keep priority. With no System32 entry, tools go at the end. Missing and empty paths stay unchanged.

### A. Direct CLI / Non-MCP Agent Calls (`rawbash.exe`)

```powershell
# Default order (pipe via -s when scripts contain double quotes under PowerShell 5.1)
'find src -name "*.ts" | sort | head -n 10' | rawbash -euo pipefail -s

# Choose a mode explicitly
rawbash --tools=before-system32 -c 'type -P find; type -P sort; type -P timeout'
rawbash --tools=prepend -c 'type -P find'
rawbash --tools=off -c 'type -P find'

# Or via environment variable (overridden by explicit CLI flags):
$env:RAWBASH_TOOLS_PRECEDENCE = 'before-system32'
rawbash -c 'find . -maxdepth 2'
```

`--tools-first` (a compatibility alias for `--tools=before-system32`) locates the sibling `tools` directory (or `RAWBASH_TOOLS_DIR`) and inserts it immediately before `System32` in the shell's `PATH`, while keeping user tools earlier in `PATH` (`git`, `node`, `python`, `rg`) ahead of `bwtools`.

### B. Node.js / TypeScript SDK

```ts
import { exec, createShellEnv } from '@rawbash/cli';

// High-level exec()
await exec('find . -name "*.json" | sort', { toolsPrecedence: 'before-system32' });

// Low-level spawn()
const env = createShellEnv(process.env, {
  envPolicy: 'allowlist',
});
```

The SDK exports `DEFAULT_TOOLS_PRECEDENCE`. Use `append` to add tools only when absent or `prepend` to move them to the front. `includeTools: false` skips insertion and preserves existing entries. Both SDK entry points clear inherited `RAWBASH_TOOLS_DIR` and set `RAWBASH_TOOLS_PRECEDENCE=off` to prevent a second native reorder.

To delegate to native rawbash, set `includeTools: false` and explicitly pass `RAWBASH_TOOLS_PRECEDENCE` in `exec`'s `env` or `createShellEnv`'s `extraEnv`, optionally with `RAWBASH_TOOLS_DIR`. Names are case-insensitive. Native modes are `off`, `before-system32` and `prepend`. Null, undefined and blank values select `off`. Other values (including SDK-only `append`) raise `RangeError`.

### C. MCP Server (`rawbash-mcp`)

```json
{
  "mcpServers": {
    "rawbash": {
      "command": "rawbash-mcp",
      "args": []
    }
  }
}
```

Or via `npx` without prior install:

```json
{
  "mcpServers": {
    "rawbash": {
      "command": "npx",
      "args": ["-y", "@rawbash/cli", "mcp"]
    }
  }
}
```

MCP reads `RAWBASH_TOOLS_PRECEDENCE` from `options.env` when supplied, otherwise from the host. Empty or unknown values use the default. `off` skips tool expansion and insertion. `tools-first` selects the default order. Explicit flags or `options.toolsPrecedence` take priority, so `--tools-first` re-enables tools even when the environment says `off`.

- `--tools-precedence <append|before-system32|prepend|off>` (or `--tools-first`)
- `--cwd <dir>`
- `--max-concurrent <n>` (default `8`)

## 3. Environment Isolation (`allowlist` vs `inherit`)

- `exec()` defaults to `envPolicy: 'allowlist'`, passing only essential OS/runtime variables (`PATH`, `PATHEXT`, `SystemRoot`, `TEMP`, `USERPROFILE`, `LOCALAPPDATA`, etc.) so host secrets (`OPENAI_API_KEY`, `ANTHROPIC_API_KEY`, `GITHUB_TOKEN`, `AWS_SECRET_ACCESS_KEY`) are not exposed to agent-executed commands.
- Use `allowEnv: ['MY_SAFE_VAR']` to forward specific host variables, or `env: { KEY: 'value' }` to inject explicit overrides.
- `createShellEnv()` and `startMcpServer()` default to `envPolicy: 'inherit'` for backward compatibility, and both accept `envPolicy: 'allowlist'`.
- On Windows, environment keys are deduplicated case-insensitively so `Path` / `PATH` never collide.

## 4. Packaging in Electron / Desktop Apps

Native Windows executables (`bash.exe`, `bwtools.exe`) cannot be spawned from inside an `.asar` archive.

### electron-builder

```json
{
  "asar": true,
  "asarUnpack": [
    "**/node_modules/@rawbash/win32-x64/**"
  ]
}
```

### Electron Forge (`forge.config.js`)

```js
module.exports = {
  packagerConfig: {
    asar: {
      unpack: '**/node_modules/@rawbash/win32-x64/**',
    },
  },
};
```

`@rawbash/cli` automatically rewrites complete `.asar` path segments to `.asar.unpacked` when locating `bash.exe` and `bwtools.exe`, and throws an actionable error if the unpacked binary is missing.

### Non-Blocking Managed Tools Cache

- `exec()` calls `ensureToolsDirAsync()` internally, keeping the Electron main process event loop unblocked on cold start.
- SDK-managed `bwtools` applets are expanded atomically into a content-hashed directory under `%LOCALAPPDATA%\rawbash\sdk-cache\<platform>-<arch>-<sha256_12>\tools` (falling back to `os.tmpdir()` if read-only), completely isolated from any standalone `%LOCALAPPDATA%\rawbash\tools` install and safe for concurrent multi-process launches.
- `skillPath` resolves lazily to `string | null` (`tryResolveSkillPath()`), so bundlers that omit `SKILL.md` never fail on module import.
