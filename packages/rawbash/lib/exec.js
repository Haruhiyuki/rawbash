import fs from 'node:fs';
import path from 'node:path';
import { spawn } from 'node:child_process';
import { filterEnv, findPathKey, reorderPathForTools, setEnvValue } from './env.js';
import { defaultPrefix, ensureToolsDirAsync } from './installer.js';
import { resolveBinaries } from './platform.js';

export const DEFAULT_EXEC_TIMEOUT_MS = 120_000;
export const DEFAULT_CLEANUP_TIMEOUT_MS = 3_000;
export const DEFAULT_MAX_OUTPUT_BYTES = 512 * 1024;

export function terminateProcessTree(child) {
    if (!child || !child.pid) return;
    if (process.platform === 'win32') {
        try {
            // rawbash.exe places descendants in an atomic Job Object with KILL_ON_JOB_CLOSE.
            child.kill('SIGKILL');
        } catch {
            // Process already exited.
        }
    } else {
        try {
            process.kill(-child.pid, 'SIGKILL');
        } catch {
            try {
                child.kill('SIGKILL');
            } catch {
                // Process already exited.
            }
        }
    }
}

function resolveExecBashPath(options) {
    if (options.bashPath !== undefined && options.bashPath !== null) {
        const raw = String(options.bashPath);
        if (!raw.trim()) {
            throw new Error('Explicit bashPath must be a non-empty path.');
        }
        // Pin relative explicit paths to the caller's current working directory before spawning
        // with a possibly different `cwd`, and never allow bare names to fall back to PATH.
        const explicit = path.resolve(raw);
        if (!fs.existsSync(explicit)) {
            throw new Error(`Explicit bashPath does not exist: ${explicit}`);
        }
        return explicit;
    }

    try {
        const resolved = resolveBinaries({ fromDir: options.fromDir });
        return path.resolve(resolved.bashPath);
    } catch (err) {
        if (!options.fromDir && process.platform === 'win32') {
            const installed = path.join(defaultPrefix(), 'bin', 'rawbash.exe');
            if (fs.existsSync(installed)) {
                return installed;
            }
        }
        throw err;
    }
}

function hasExplicitKey(obj, name) {
    if (!obj || typeof obj !== 'object') return false;
    if (process.platform === 'win32') {
        const lower = name.toLowerCase();
        return Object.keys(obj).some((k) => k.toLowerCase() === lower);
    }
    return Object.prototype.hasOwnProperty.call(obj, name);
}

async function resolveExecToolsDir(options) {
    if (options.includeTools === false) {
        return null;
    }
    if (options.toolsDir !== undefined && options.toolsDir !== null) {
        const raw = String(options.toolsDir);
        if (!raw.trim()) return null;
        const explicit = path.resolve(raw);
        if (!fs.existsSync(explicit)) {
            throw new Error(`Explicit toolsDir does not exist: ${explicit}`);
        }
        return explicit;
    }

    // Separate locating optional bwtools.exe from expanding it:
    // if bwtools.exe is unavailable (e.g. host POSIX bash test without bwtools), tolerate null;
    // once bwtools.exe IS located, any expansion failure must reject instead of silently running
    // with wrong System32 command semantics.
    let bwtoolsPath = null;
    try {
        const resolved = resolveBinaries({ fromDir: options.fromDir });
        bwtoolsPath = resolved.bwtoolsPath || null;
    } catch (err) {
        if (options.fromDir) {
            throw err;
        }
        if (process.platform === 'win32') {
            const installedTools = path.join(defaultPrefix(), 'tools');
            if (fs.existsSync(installedTools)) {
                return installedTools;
            }
        }
        return null;
    }

    if (!bwtoolsPath) {
        return null;
    }

    return await ensureToolsDirAsync(undefined, { fromDir: options.fromDir, bwtoolsPath });
}

async function awaitWithDeadlineAndAbort(promise, { timeoutMs, signal, startTime }) {
    if (signal && signal.aborted) {
        return { kind: 'cancelled' };
    }
    let remainingMs = null;
    if (timeoutMs !== null && timeoutMs > 0) {
        remainingMs = timeoutMs - (Date.now() - startTime);
        if (remainingMs <= 0) {
            return { kind: 'timedOut' };
        }
    }

    return await new Promise((resolve, reject) => {
        let done = false;
        let timer = null;

        const cleanup = () => {
            if (timer) {
                clearTimeout(timer);
                timer = null;
            }
            if (signal) {
                signal.removeEventListener('abort', onAbort);
            }
        };

        const onAbort = () => {
            if (done) return;
            done = true;
            cleanup();
            resolve({ kind: 'cancelled' });
        };

        if (signal) {
            signal.addEventListener('abort', onAbort, { once: true });
        }
        if (remainingMs !== null) {
            timer = setTimeout(() => {
                if (done) return;
                done = true;
                cleanup();
                resolve({ kind: 'timedOut' });
            }, remainingMs);
        }

        promise.then(
            (value) => {
                if (done) return;
                done = true;
                cleanup();
                resolve({ kind: 'ok', value });
            },
            (err) => {
                if (done) return;
                done = true;
                cleanup();
                reject(err);
            }
        );
    });
}

export async function exec(command, options = {}) {
    if (typeof command !== 'string') {
        throw new TypeError('exec(command, options): `command` must be a string.');
    }

    const timeoutMs = options.timeoutMs === undefined ? DEFAULT_EXEC_TIMEOUT_MS : options.timeoutMs;
    if (timeoutMs !== null && (typeof timeoutMs !== 'number' || !Number.isFinite(timeoutMs) || timeoutMs < 0)) {
        throw new RangeError('exec(command, options): `timeoutMs` must be a non-negative finite number or null.');
    }

    const cleanupTimeoutMs = options.cleanupTimeoutMs === undefined
        ? DEFAULT_CLEANUP_TIMEOUT_MS
        : options.cleanupTimeoutMs;
    if (typeof cleanupTimeoutMs !== 'number' || !Number.isFinite(cleanupTimeoutMs) || cleanupTimeoutMs < 50) {
        throw new RangeError('exec(command, options): `cleanupTimeoutMs` must be a finite number >= 50.');
    }

    const maxOutputBytes = options.maxOutputBytes === undefined
        ? DEFAULT_MAX_OUTPUT_BYTES
        : options.maxOutputBytes;
    if (typeof maxOutputBytes !== 'number' || !Number.isFinite(maxOutputBytes) || maxOutputBytes < 0) {
        throw new RangeError('exec(command, options): `maxOutputBytes` must be a non-negative finite number.');
    }

    const envPolicy = options.envPolicy || 'allowlist';
    const toolsPrecedence = options.toolsPrecedence || 'append';
    const signal = options.signal || null;

    const workdir = options.cwd ? path.resolve(options.cwd) : process.cwd();
    let cwdStat;
    try {
        cwdStat = fs.statSync(workdir);
    } catch {
        throw new Error(`Working directory does not exist: ${workdir}`);
    }
    if (!cwdStat.isDirectory()) {
        throw new Error(`Working directory is not a directory: ${workdir}`);
    }

    const bashPath = resolveExecBashPath(options);

    // Validate envPolicy and toolsPrecedence upfront even if signal is already aborted.
    const childEnv = filterEnv(options.baseEnv || process.env, {
        envPolicy,
        allowEnv: options.allowEnv,
        extraEnv: options.env,
    });
    // Validate precedence upfront before any async work or spawn.
    reorderPathForTools('', '', toolsPrecedence);

    // Prevent inherited RAWBASH_TOOLS_PRECEDENCE / RAWBASH_TOOLS_DIR from re-sorting PATH inside
    // rawbash.exe and overriding the SDK's explicit toolsPrecedence (unless explicitly passed in options.env).
    if (!hasExplicitKey(options.env, 'RAWBASH_TOOLS_PRECEDENCE')) {
        setEnvValue(childEnv, 'RAWBASH_TOOLS_PRECEDENCE', undefined);
    }
    if (!hasExplicitKey(options.env, 'RAWBASH_TOOLS_DIR')) {
        setEnvValue(childEnv, 'RAWBASH_TOOLS_DIR', undefined);
    }

    const startTime = Date.now();

    if (signal && signal.aborted) {
        return {
            stdout: '',
            stderr: '',
            exitCode: null,
            signal: null,
            timedOut: false,
            cancelled: true,
            truncated: false,
            cleanupTimedOut: false,
            durationMs: 0,
        };
    }

    // Enforce timeoutMs and AbortSignal during cold-start tools preparation as well,
    // without cancelling shared in-flight expansion for other callers.
    const prepOutcome = await awaitWithDeadlineAndAbort(resolveExecToolsDir(options), {
        timeoutMs,
        signal,
        startTime,
    });
    if (prepOutcome.kind === 'cancelled' || prepOutcome.kind === 'timedOut') {
        return {
            stdout: '',
            stderr: '',
            exitCode: null,
            signal: null,
            timedOut: prepOutcome.kind === 'timedOut',
            cancelled: prepOutcome.kind === 'cancelled',
            truncated: false,
            cleanupTimedOut: false,
            durationMs: Math.max(0, Date.now() - startTime),
        };
    }

    const toolsDir = prepOutcome.value;
    if (toolsDir) {
        const pathKey = findPathKey(childEnv);
        childEnv[pathKey] = reorderPathForTools(childEnv[pathKey] || '', toolsDir, toolsPrecedence, {
            env: childEnv,
        });
    }

    let remainingTimeoutMs = null;
    if (timeoutMs !== null && timeoutMs > 0) {
        remainingTimeoutMs = timeoutMs - (Date.now() - startTime);
        if (remainingTimeoutMs <= 0) {
            return {
                stdout: '',
                stderr: '',
                exitCode: null,
                signal: null,
                timedOut: true,
                cancelled: false,
                truncated: false,
                cleanupTimedOut: false,
                durationMs: Math.max(0, Date.now() - startTime),
            };
        }
    }

    return await new Promise((resolve, reject) => {
        const child = spawn(bashPath, ['-s'], {
            cwd: workdir,
            env: childEnv,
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
        let cleanupTimedOut = false;
        let killing = false;
        let settled = false;
        let timeoutTimer = null;
        let cleanupTimer = null;

        const clearTimersAndSignal = () => {
            if (timeoutTimer) {
                clearTimeout(timeoutTimer);
                timeoutTimer = null;
            }
            if (cleanupTimer) {
                clearTimeout(cleanupTimer);
                cleanupTimer = null;
            }
            if (signal) {
                signal.removeEventListener('abort', onAbort);
            }
        };

        const finalizeResolve = (code, exitSignal) => {
            if (settled) return;
            settled = true;
            clearTimersAndSignal();
            const durationMs = Math.max(0, Date.now() - startTime);
            const killedByHost = timedOut || cancelled;
            resolve({
                stdout: Buffer.concat(stdoutChunks).toString('utf8'),
                stderr: Buffer.concat(stderrChunks).toString('utf8'),
                exitCode: killedByHost ? null : (typeof code === 'number' ? code : null),
                signal: exitSignal || null,
                timedOut,
                cancelled,
                truncated,
                cleanupTimedOut,
                durationMs,
            });
        };

        const beginTermination = (reason) => {
            if (settled || killing) return;
            killing = true;
            if (reason === 'timeout') {
                timedOut = true;
            } else if (reason === 'cancel') {
                cancelled = true;
            }
            if (timeoutTimer) {
                clearTimeout(timeoutTimer);
                timeoutTimer = null;
            }
            terminateProcessTree(child);
            // Wait for root child `close` + pipe drain up to cleanupTimeoutMs.
            cleanupTimer = setTimeout(() => {
                cleanupTimedOut = true;
                try { child.stdout?.destroy(); } catch {}
                try { child.stderr?.destroy(); } catch {}
                try { child.stdin?.destroy(); } catch {}
                finalizeResolve(null, 'SIGKILL');
            }, cleanupTimeoutMs);
        };

        const onAbort = () => beginTermination('cancel');
        if (signal) {
            signal.addEventListener('abort', onAbort, { once: true });
        }

        if (remainingTimeoutMs !== null && remainingTimeoutMs > 0) {
            timeoutTimer = setTimeout(() => beginTermination('timeout'), remainingTimeoutMs);
        }

        const handleStreamChunk = (chunks, userCallback) => (chunk) => {
            if (totalBytes >= maxOutputBytes) {
                truncated = true;
                return;
            }
            const remaining = maxOutputBytes - totalBytes;
            let accepted = chunk;
            if (chunk.length > remaining) {
                accepted = chunk.subarray(0, remaining);
                truncated = true;
            }
            totalBytes += accepted.length;
            chunks.push(accepted);
            if (typeof userCallback === 'function') {
                try {
                    userCallback(accepted);
                } catch {
                    // Protect child lifecycle from user callback exceptions.
                }
            }
        };

        child.stdout.on('data', handleStreamChunk(stdoutChunks, options.onStdout));
        child.stderr.on('data', handleStreamChunk(stderrChunks, options.onStderr));

        child.on('error', (err) => {
            if (settled) return;
            settled = true;
            clearTimersAndSignal();
            reject(err);
        });

        child.on('close', (code, exitSignal) => {
            finalizeResolve(code, exitSignal);
        });

        child.stdin.on('error', () => {
            // Ignore EPIPE if script exits before consuming stdin.
        });
        const script = command.endsWith('\n') ? command : `${command}\n`;
        child.stdin.end(script, 'utf8');
    });
}
