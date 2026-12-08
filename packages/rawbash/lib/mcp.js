import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import readline from 'node:readline';
import { spawn } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const SERVER_INFO = { name: 'rawbash', version: '0.2.2' };
const DEFAULT_PROTOCOL = '2024-11-05';
const SUPPORTED_PROTOCOLS = new Set(['2024-11-05', '2025-03-26', '2025-06-18']);
const MAX_OUTPUT_BYTES = 512 * 1024;
const DEFAULT_TIMEOUT_MS = 120_000;
const MAX_TIMEOUT_MS = 600_000;
const UPDATE_CHECK_INTERVAL_SEC = 86_400;

function maybeRefreshUpdateCache() {
    if (process.env.CI || process.env.RAWBASH_NO_UPDATE_CHECK === '1' || process.env.RAWBASH_NO_UPDATE_CHECK === 'true') {
        return;
    }
    const cacheFile = process.env.RAWBASH_UPDATE_FILE
        ? path.resolve(process.env.RAWBASH_UPDATE_FILE)
        : (process.platform === 'win32'
            ? path.join(process.env.LOCALAPPDATA || path.join(os.homedir(), 'AppData', 'Local'), 'rawbash', 'update-check.json')
            : path.join(os.homedir(), '.rawbash-update'));
    const nowSec = Math.floor(Date.now() / 1000);
    try {
        if (fs.existsSync(cacheFile)) {
            const prev = JSON.parse(fs.readFileSync(cacheFile, 'utf8'));
            if (prev && typeof prev.checkedAt === 'number' && nowSec - prev.checkedAt < UPDATE_CHECK_INTERVAL_SEC) {
                return;
            }
        }
    } catch {
        // Ignore malformed cache and refresh below.
    }
    fetch('https://api.github.com/repos/Haruhiyuki/rawbash/releases/latest', {
        headers: { 'User-Agent': 'rawbash-mcp', Accept: 'application/vnd.github+json' },
        signal: AbortSignal.timeout(2500),
    })
        .then((res) => (res.ok ? res.json() : null))
        .then((data) => {
            const m = data && typeof data.tag_name === 'string' && data.tag_name.match(/^v?(\d+\.\d+\.\d+)/i);
            if (!m) return;
            fs.mkdirSync(path.dirname(cacheFile), { recursive: true });
            fs.writeFileSync(cacheFile, `${JSON.stringify({ latest: m[1], checkedAt: nowSec, source: 'github' })}\n`, 'utf8');
        })
        .catch(() => {
            // Best-effort offline-safe check.
        });
}

const TOOL_SCHEMA = {
    name: 'bash',
    description:
        'Execute a GNU Bash 5.2 command or multi-line script natively via rawbash ' +
        '(direct Win32 pipes, UTF-8 safe, no PowerShell quoting mangling, Job Object / process-group cleanup on exit or timeout).',
    inputSchema: {
        type: 'object',
        properties: {
            command: {
                type: 'string',
                description: 'Bash command or multi-line script to run (passed via stdin to rawbash -s).',
            },
            cwd: {
                type: 'string',
                description: 'Optional working directory (native OS path). Defaults to the server working directory.',
            },
            timeout_ms: {
                type: 'integer',
                description: 'Optional timeout in milliseconds (100 to 600000, default 120000).',
                minimum: 100,
                maximum: MAX_TIMEOUT_MS,
            },
        },
        required: ['command'],
        additionalProperties: false,
    },
};

function appendPathBack(env, dir) {
    if (!dir || !fs.existsSync(dir)) return env;
    const out = { ...env };
    const sep = process.platform === 'win32' ? ';' : ':';
    const pathKey = Object.keys(out).find((k) => k.toLowerCase() === 'path') || 'PATH';
    const current = out[pathKey] || '';
    const entries = current.split(sep).filter(Boolean);
    const norm = (s) => (process.platform === 'win32' ? s.trim().replace(/[\\/]+$/, '').toLowerCase() : s.trim());
    if (!entries.some((e) => norm(e) === norm(dir))) {
        out[pathKey] = current ? `${current}${sep}${dir}` : dir;
    }
    return out;
}

function autoResolveRuntime(options = {}) {
    const explicitEnv = options.env || null;
    const explicitTools = options.toolsDir || null;

    if (options.bashPath && fs.existsSync(options.bashPath)) {
        return { bashPath: options.bashPath, toolsDir: explicitTools, env: explicitEnv };
    }
    if (process.env.RAWBASH_BIN && fs.existsSync(process.env.RAWBASH_BIN)) {
        return { bashPath: process.env.RAWBASH_BIN, toolsDir: explicitTools, env: explicitEnv };
    }

    const here = path.dirname(fileURLToPath(import.meta.url));
    const exeName = process.platform === 'win32' ? 'rawbash.exe' : 'bash';
    const altExe = process.platform === 'win32' ? 'bash.exe' : 'bash';
    const localAppData = process.env.LOCALAPPDATA || path.join(os.homedir(), 'AppData', 'Local');

    const candidateRoots = [
        path.resolve(here, '..'),
        path.join(localAppData, 'rawbash'),
    ];
    for (const root of candidateRoots) {
        const binDir = path.join(root, 'bin');
        for (const name of [exeName, altExe]) {
            const p = path.join(binDir, name);
            if (fs.existsSync(p)) {
                const discoveredTools = path.join(root, 'tools');
                return {
                    bashPath: p,
                    toolsDir: explicitTools || (fs.existsSync(discoveredTools) ? discoveredTools : null),
                    env: explicitEnv,
                };
            }
        }
    }

    return {
        bashPath: process.env.RAWBASH_BIN || (process.platform === 'win32' ? 'rawbash.exe' : 'bash'),
        toolsDir: explicitTools,
        env: explicitEnv,
    };
}

function terminateTree(child) {
    if (!child || !child.pid) return;
    if (process.platform === 'win32') {
        try {
            child.kill('SIGKILL');
        } catch {
            // Child already exited.
        }
    } else {
        try {
            process.kill(-child.pid, 'SIGKILL');
        } catch {
            try {
                child.kill('SIGKILL');
            } catch {
                // Already exited.
            }
        }
    }
    try { child.stdout?.destroy(); } catch {}
    try { child.stderr?.destroy(); } catch {}
}

function runCommand(runtime, { command, cwd, timeoutMs, onStart }) {
    return new Promise((resolve) => {
        const workdir = cwd ? path.resolve(cwd) : process.cwd();
        if (!fs.existsSync(workdir)) {
            resolve({
                stdout: '',
                stderr: `Working directory does not exist: ${workdir}`,
                exitCode: 1,
                timedOut: false,
                cancelled: false,
                spawnError: true,
            });
            return;
        }

        const baseEnv = runtime.env
            ? appendPathBack(runtime.env, runtime.toolsDir)
            : appendPathBack(process.env, runtime.toolsDir);

        const child = spawn(runtime.bashPath, ['-s'], {
            cwd: workdir,
            env: baseEnv,
            stdio: ['pipe', 'pipe', 'pipe'],
            detached: process.platform !== 'win32',
            windowsHide: true,
        });

        const stdoutChunks = [];
        const stderrChunks = [];
        let totalBytes = 0;
        let truncated = false;
        let timedOut = false;
        let cancelled = false;
        let settled = false;

        const finish = (result) => {
            if (settled) return;
            settled = true;
            clearTimeout(timer);
            resolve(result);
        };

        const cancel = () => {
            if (settled) return;
            cancelled = true;
            terminateTree(child);
            const stdout = Buffer.concat(stdoutChunks).toString('utf8');
            const stderr = Buffer.concat(stderrChunks).toString('utf8');
            finish({ stdout, stderr, exitCode: 130, timedOut: false, cancelled: true, spawnError: false });
        };

        if (onStart) onStart({ cancel });

        const collect = (chunks) => (chunk) => {
            if (totalBytes >= MAX_OUTPUT_BYTES) {
                truncated = true;
                return;
            }
            const remaining = MAX_OUTPUT_BYTES - totalBytes;
            if (chunk.length > remaining) {
                chunks.push(chunk.subarray(0, remaining));
                totalBytes += remaining;
                truncated = true;
            } else {
                chunks.push(chunk);
                totalBytes += chunk.length;
            }
        };

        child.stdout.on('data', collect(stdoutChunks));
        child.stderr.on('data', collect(stderrChunks));

        const timer = setTimeout(() => {
            timedOut = true;
            terminateTree(child);
            const stdout = Buffer.concat(stdoutChunks).toString('utf8');
            const stderr = Buffer.concat(stderrChunks).toString('utf8');
            finish({ stdout, stderr, exitCode: 124, timedOut: true, cancelled: false, spawnError: false });
        }, timeoutMs);

        child.on('error', (err) => {
            finish({
                stdout: '',
                stderr: `Failed to spawn ${runtime.bashPath}: ${err.message}`,
                exitCode: 127,
                timedOut: false,
                cancelled: false,
                spawnError: true,
            });
        });

        child.on('close', (code, signal) => {
            let stdout = Buffer.concat(stdoutChunks).toString('utf8');
            const stderr = Buffer.concat(stderrChunks).toString('utf8');
            if (truncated) {
                stdout += '\n[output truncated at 512 KB]';
            }
            finish({
                stdout,
                stderr,
                exitCode: timedOut ? 124 : (cancelled ? 130 : (typeof code === 'number' ? code : (signal ? 128 : 1))),
                timedOut,
                cancelled,
                spawnError: false,
            });
        });

        child.stdin.on('error', () => {
            // Ignore EPIPE when command exits before consuming stdin.
        });
        const script = command.endsWith('\n') ? command : `${command}\n`;
        child.stdin.end(script, 'utf8');
    });
}

function formatToolOutput(res, timeoutMs) {
    const parts = [];
    if (res.stdout) parts.push(res.stdout.replace(/\r?\n$/, ''));
    if (res.stderr) parts.push(`[stderr]\n${res.stderr.replace(/\r?\n$/, '')}`);
    if (res.cancelled) {
        parts.push('[cancelled by client; process tree terminated]');
    } else if (res.timedOut) {
        parts.push(`[timed out after ${timeoutMs} ms; process tree terminated]`);
    } else if (res.exitCode !== 0) {
        parts.push(`[exit_code: ${res.exitCode}]`);
    }
    return parts.length ? parts.join('\n') : '(no output)';
}

function send(msg) {
    process.stdout.write(`${JSON.stringify(msg)}\n`);
}

function sendResult(id, result) {
    send({ jsonrpc: '2.0', id, result });
}

function sendError(id, code, message) {
    send({ jsonrpc: '2.0', id, error: { code, message } });
}

export function startMcpServer(options = {}) {
    const runtime = autoResolveRuntime(options);
    const defaultCwd = options.cwd ? path.resolve(options.cwd) : null;
    const activeCalls = new Map();
    const cancelledIds = new Set();
    maybeRefreshUpdateCache();

    const rl = readline.createInterface({
        input: process.stdin,
        crlfDelay: Infinity,
    });

    async function handleToolCall(id, params) {
        const toolName = params && params.name;
        const args = (params && params.arguments) || {};
        if (toolName !== 'bash') {
            sendError(id, -32602, `Unknown tool: ${toolName}`);
            return;
        }
        if (typeof args.command !== 'string' || !args.command.trim()) {
            sendResult(id, {
                content: [{ type: 'text', text: 'Invalid arguments: `command` must be a non-empty string.' }],
                isError: true,
            });
            return;
        }
        if (cancelledIds.delete(id)) {
            sendResult(id, {
                content: [{ type: 'text', text: '[cancelled by client]' }],
                isError: true,
            });
            return;
        }
        const cwd = typeof args.cwd === 'string' && args.cwd.trim() ? args.cwd : defaultCwd;
        let timeoutMs = DEFAULT_TIMEOUT_MS;
        if (typeof args.timeout_ms === 'number' && Number.isFinite(args.timeout_ms)) {
            timeoutMs = Math.max(100, Math.min(MAX_TIMEOUT_MS, Math.floor(args.timeout_ms)));
        }
        try {
            const res = await runCommand(runtime, {
                command: args.command,
                cwd,
                timeoutMs,
                onStart: (ctrl) => {
                    activeCalls.set(id, ctrl);
                    if (cancelledIds.delete(id)) ctrl.cancel();
                },
            });
            activeCalls.delete(id);
            sendResult(id, {
                content: [{ type: 'text', text: formatToolOutput(res, timeoutMs) }],
                isError: Boolean(res.spawnError || res.timedOut || res.cancelled || res.exitCode !== 0),
            });
        } catch (err) {
            activeCalls.delete(id);
            sendError(id, -32603, err.message || 'Internal error');
        }
    }

    function handleMessage(msg) {
        if (!msg || msg.jsonrpc !== '2.0' || typeof msg.method !== 'string') {
            if (msg && Object.prototype.hasOwnProperty.call(msg, 'id')) {
                sendError(msg.id, -32600, 'Invalid Request');
            }
            return;
        }

        const hasId = Object.prototype.hasOwnProperty.call(msg, 'id') && msg.id !== undefined;
        const { id, method, params } = msg;

        if (method === 'initialize') {
            const requested = params && typeof params.protocolVersion === 'string'
                ? params.protocolVersion
                : DEFAULT_PROTOCOL;
            const protocolVersion = SUPPORTED_PROTOCOLS.has(requested) ? requested : DEFAULT_PROTOCOL;
            if (hasId) {
                sendResult(id, {
                    protocolVersion,
                    capabilities: { tools: {} },
                    serverInfo: SERVER_INFO,
                });
            }
            return;
        }

        if (method === 'notifications/initialized') {
            return;
        }

        if (method === 'notifications/cancelled') {
            const reqId = params && params.requestId;
            if (reqId !== undefined) {
                const ctrl = activeCalls.get(reqId);
                if (ctrl) ctrl.cancel();
                else cancelledIds.add(reqId);
            }
            return;
        }

        if (method === 'ping') {
            if (hasId) sendResult(id, {});
            return;
        }

        if (method === 'tools/list') {
            if (hasId) sendResult(id, { tools: [TOOL_SCHEMA] });
            return;
        }

        if (method === 'tools/call') {
            if (!hasId) return;
            void handleToolCall(id, params);
            return;
        }

        if (hasId) {
            sendError(id, -32601, `Method not found: ${method}`);
        }
    }

    rl.on('line', (line) => {
        const trimmed = line.trim();
        if (!trimmed) return;
        let parsed;
        try {
            parsed = JSON.parse(trimmed);
        } catch {
            sendError(null, -32700, 'Parse error');
            return;
        }
        handleMessage(parsed);
    });

    const cleanupAll = () => {
        for (const ctrl of activeCalls.values()) {
            ctrl.cancel();
        }
        activeCalls.clear();
    };
    process.once('SIGTERM', cleanupAll);
    process.once('SIGINT', cleanupAll);
    process.stdout.once('error', cleanupAll);

    return rl;
}

const isMain = process.argv[1] && path.resolve(process.argv[1]) === path.resolve(fileURLToPath(import.meta.url));
if (isMain) {
    startMcpServer();
}
