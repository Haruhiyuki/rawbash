import { DEFAULT_TOOLS_PRECEDENCE, readToolsControls } from './env.js';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import readline from 'node:readline';
import { fileURLToPath } from 'node:url';
import { exec, DEFAULT_MAX_OUTPUT_BYTES } from './exec.js';

const SERVER_INFO = { name: 'rawbash', version: '0.3.5' };
const DEFAULT_PROTOCOL = '2024-11-05';
const SUPPORTED_PROTOCOLS = new Set(['2024-11-05', '2025-03-26', '2025-06-18']);
const DEFAULT_TIMEOUT_MS = 120_000;
const MAX_TIMEOUT_MS = 600_000;
const DEFAULT_MAX_CONCURRENT_CALLS = 8;
const UPDATE_CHECK_INTERVAL_SEC = 86_400;
const VALID_PRECEDENCE = new Set(['append', 'before-system32', 'prepend']);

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

export function resolveMcpToolsPolicy(options = {}) {
    const explicit = options.toolsPrecedence;
    const raw = explicit ?? readToolsControls(options.env ?? process.env).RAWBASH_TOOLS_PRECEDENCE;
    const mode = String(raw ?? '').trim().toLowerCase();
    if (explicit != null && !VALID_PRECEDENCE.has(mode) && mode !== 'off' && mode !== 'tools-first') {
        throw new RangeError(`Invalid toolsPrecedence '${raw}'. Expected append, before-system32, tools-first, prepend or off.`);
    }
    return {
        includeTools: mode !== 'off',
        toolsPrecedence: VALID_PRECEDENCE.has(mode) ? mode : DEFAULT_TOOLS_PRECEDENCE,
    };
}

function findExecutableInPath(names, env = process.env) {
    const sep = process.platform === 'win32' ? ';' : ':';
    const pathKey = Object.keys(env || {}).find((k) => k.toLowerCase() === 'path') || 'PATH';
    const raw = (env && env[pathKey]) || '';
    if (!raw) return null;
    for (const rawDir of raw.split(sep)) {
        const dir = rawDir.trim().replace(/^"(.*)"$/, '$1');
        if (!dir) continue;
        for (const name of names) {
            const candidate = path.join(dir, name);
            try {
                if (fs.existsSync(candidate) && fs.statSync(candidate).isFile()) {
                    return path.resolve(candidate);
                }
            } catch {
                // Ignore inaccessible PATH entries.
            }
        }
    }
    return null;
}

function discoverSiblingTools(bashPath) {
    const siblingTools = path.resolve(path.dirname(bashPath), '..', 'tools');
    try {
        if (!fs.existsSync(siblingTools) || !fs.statSync(siblingTools).isDirectory()) {
            return null;
        }
        if (process.platform === 'win32' &&
            !fs.existsSync(path.join(siblingTools, 'find.exe')) &&
            !fs.existsSync(path.join(siblingTools, 'sort.exe'))) {
            return null;
        }
        return siblingTools;
    } catch {
        return null;
    }
}

function autoResolveRuntime(options = {}) {
    const explicitEnv = options.env || null;
    const explicitTools = options.toolsDir ? path.resolve(options.toolsDir) : null;
    const policy = resolveMcpToolsPolicy(options);
    const envPolicy = options.envPolicy || 'inherit';

    if (options.bashPath) {
        const pinned = path.resolve(options.bashPath);
        if (!fs.existsSync(pinned)) {
            throw new Error(`Explicit bashPath does not exist: ${pinned}`);
        }
        return {
            bashPath: pinned,
            toolsDir: explicitTools || discoverSiblingTools(pinned),
            env: explicitEnv,
            ...policy,
            envPolicy,
        };
    }
    if (process.env.RAWBASH_BIN && fs.existsSync(process.env.RAWBASH_BIN)) {
        const pinned = path.resolve(process.env.RAWBASH_BIN);
        return {
            bashPath: pinned,
            toolsDir: explicitTools || discoverSiblingTools(pinned),
            env: explicitEnv,
            ...policy,
            envPolicy,
        };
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
                const pinned = path.resolve(p);
                return {
                    bashPath: pinned,
                    toolsDir: explicitTools || discoverSiblingTools(pinned),
                    env: explicitEnv,
                    ...policy,
                    envPolicy,
                };
            }
        }
    }

    // Preserve auto-discovery for custom-prefix installs exposed on PATH.
    const fromPath = findExecutableInPath(
        process.platform === 'win32' ? ['rawbash.exe', 'bash.exe'] : ['rawbash', 'bash'],
        explicitEnv || process.env
    );
    if (fromPath) {
        return {
            bashPath: fromPath,
            toolsDir: explicitTools || discoverSiblingTools(fromPath),
            env: explicitEnv,
            ...policy,
            envPolicy,
        };
    }

    return {
        bashPath: null,
        toolsDir: explicitTools,
        env: explicitEnv,
        ...policy,
        envPolicy,
    };
}

function formatByteLimit(bytes) {
    if (bytes >= 1024 && bytes % 1024 === 0) {
        return `${bytes / 1024} KB`;
    }
    return `${bytes} bytes`;
}

function formatToolOutput(res, timeoutMs, maxOutputBytes) {
    const parts = [];
    let stdout = res.stdout || '';
    if (res.truncated) {
        stdout += `\n[output truncated at ${formatByteLimit(maxOutputBytes)}]`;
    }
    if (stdout) parts.push(stdout.replace(/\r?\n$/, ''));
    if (res.stderr) parts.push(`[stderr]\n${res.stderr.replace(/\r?\n$/, '')}`);
    if (res.cancelled) {
        parts.push(
            res.cleanupTimedOut
                ? '[cancelled by client; cleanup timed out — descendant processes may still be running]'
                : '[cancelled by client; process tree terminated]'
        );
    } else if (res.timedOut) {
        parts.push(
            res.cleanupTimedOut
                ? `[timed out after ${timeoutMs} ms; cleanup timed out — descendant processes may still be running]`
                : `[timed out after ${timeoutMs} ms; process tree terminated]`
        );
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
    const maxConcurrentCalls = Number.isInteger(options.maxConcurrentCalls) && options.maxConcurrentCalls > 0
        ? options.maxConcurrentCalls
        : DEFAULT_MAX_CONCURRENT_CALLS;
    const maxOutputBytes = typeof options.maxOutputBytes === 'number' && options.maxOutputBytes >= 0
        ? options.maxOutputBytes
        : DEFAULT_MAX_OUTPUT_BYTES;
    const activeCalls = new Map();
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
        if (activeCalls.size >= maxConcurrentCalls) {
            sendResult(id, {
                content: [{ type: 'text', text: `Too many concurrent tool calls (limit: ${maxConcurrentCalls}).` }],
                isError: true,
            });
            return;
        }
        const cwd = typeof args.cwd === 'string' && args.cwd.trim() ? args.cwd : defaultCwd;
        let timeoutMs = DEFAULT_TIMEOUT_MS;
        if (typeof args.timeout_ms === 'number' && Number.isFinite(args.timeout_ms)) {
            timeoutMs = Math.max(100, Math.min(MAX_TIMEOUT_MS, Math.floor(args.timeout_ms)));
        }

        const controller = new AbortController();
        activeCalls.set(id, controller);
        try {
            const res = await exec(args.command, {
                bashPath: runtime.bashPath || undefined,
                toolsDir: runtime.toolsDir || undefined,
                includeTools: runtime.includeTools && (runtime.toolsDir !== null || !runtime.bashPath),
                toolsPrecedence: runtime.toolsPrecedence,
                envPolicy: runtime.envPolicy,
                baseEnv: runtime.env || process.env,
                cwd: cwd || undefined,
                timeoutMs,
                maxOutputBytes,
                signal: controller.signal,
            });
            activeCalls.delete(id);
            sendResult(id, {
                content: [{ type: 'text', text: formatToolOutput(res, timeoutMs, maxOutputBytes) }],
                isError: Boolean(res.timedOut || res.cancelled || res.exitCode !== 0),
            });
        } catch (err) {
            activeCalls.delete(id);
            sendResult(id, {
                content: [{ type: 'text', text: `[stderr]\n${err.message || 'Execution error'}` }],
                isError: true,
            });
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
                const controller = activeCalls.get(reqId);
                if (controller) {
                    controller.abort();
                }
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
        for (const controller of activeCalls.values()) {
            controller.abort();
        }
        activeCalls.clear();
    };
    process.once('SIGTERM', cleanupAll);
    process.once('SIGINT', cleanupAll);
    process.stdout.once('error', cleanupAll);

    return rl;
}

function parseStandaloneArgs(argv) {
    const opts = {};
    for (let i = 0; i < argv.length; i += 1) {
        const a = argv[i];
        if (a === '--cwd' && argv[i + 1]) {
            opts.cwd = argv[++i];
        } else if (a === '--tools-precedence' && argv[i + 1]) {
            opts.toolsPrecedence = argv[++i];
        } else if (a === '--tools-first') {
            opts.toolsPrecedence = DEFAULT_TOOLS_PRECEDENCE;
        } else if (a === '--max-concurrent' && argv[i + 1]) {
            const n = Number.parseInt(argv[++i], 10);
            if (Number.isInteger(n) && n > 0) opts.maxConcurrentCalls = n;
        } else if (a === '--bash' && argv[i + 1]) {
            opts.bashPath = argv[++i];
        }
    }
    return opts;
}

const isMain = process.argv[1] && path.resolve(process.argv[1]) === path.resolve(fileURLToPath(import.meta.url));
if (isMain) {
    startMcpServer(parseStandaloneArgs(process.argv.slice(2)));
}
