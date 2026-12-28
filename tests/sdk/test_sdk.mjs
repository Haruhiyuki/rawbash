import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { resolveMcpToolsPolicy } from '../../packages/rawbash/lib/mcp.js';
import { spawn, spawnSync } from 'node:child_process';
import {
    DEFAULT_ALLOWLIST_WIN32,
    DEFAULT_TOOLS_PRECEDENCE,
    createShellEnv,
    ensureToolsDir,
    ensureToolsDirAsync,
    exec,
    filterEnv,
    hasAsarArchiveSegment,
    reorderPathForTools,
    resolveBinaries,
    resolveSkillTargets,
    resolveUnpackedPath,
    skillPath,
    tryResolveSkillPath,
} from '../../packages/rawbash/index.js';

const HOST_BASH = process.env.TEST_BASH_PATH || (process.platform === 'win32' ? path.resolve('build/src/bash.exe') : '/bin/bash');
const BUILT_BASH = path.resolve(
    process.env.BUILT_BASH_PATH || (process.platform === 'win32' ? 'build/src/bash.exe' : 'build-host/src/bash')
);
const NODE_BIN_POSIX = process.execPath.replace(/\\/g, '/');
let passed = 0;

function testBuilt(name, fn) {
    if (fs.existsSync(BUILT_BASH)) return test(name, fn);
    console.log(`  [SKIP] ${name} (missing ${BUILT_BASH})`);
}

async function test(name, fn) {
    try {
        await fn();
        passed += 1;
        console.log(`  [PASS] ${name}`);
    } catch (err) {
        console.error(`  [FAIL] ${name}`);
        console.error(err);
        process.exitCode = 1;
    }
}

console.log(`Running rawbash SDK & MCP tests (bash=${HOST_BASH})...`);

await test('default tools order preserves isolated PATH and literal spaces', () => {
    assert.equal(DEFAULT_TOOLS_PRECEDENCE, 'before-system32');
    const win = { platform: 'win32', env: { SystemRoot: 'C:/Windows' } };
    const order = (raw, dir) => reorderPathForTools(raw, dir, undefined, win);
    const raw = 'first;C:/Windows/System32;last';
    assert.equal(order(raw, 'tools'), 'first;tools;C:/Windows/System32;last');
    for (const value of [undefined, null, '']) assert.equal(order(value, 'tools'), value);
    assert.equal(order(raw, 'bad;dir'), raw);
    assert.equal(order(raw, '"%windir%/SYSTEM32/"'), raw);
    assert.equal(order(' tools;tools ;tools', 'tools'), ' tools;tools ;tools');
    assert.equal(order(raw, ' tools '), 'first; tools ;C:/Windows/System32;last');
    assert.equal(reorderPathForTools('/bin', 'a:b', undefined, { platform: 'linux' }), '/bin');
});

await test('createShellEnv owns PATH even when tools are disabled', () => {
    const base = Object.freeze({
        Path: 'C:/Windows/System32;other', SystemRoot: 'C:/Windows',
        rawbash_tools_precedence: 'prepend', Rawbash_Tools_Dir: 'inherited',
    });
    const options = { platform: 'win32', toolsDir: 'tools' };
    assert.equal(createShellEnv(base, options).Path, 'tools;' + base.Path);
    const disabled = { ...options, includeTools: false };
    assert.deepEqual(createShellEnv(base, disabled), {
        Path: base.Path, SystemRoot: base.SystemRoot, RAWBASH_TOOLS_PRECEDENCE: 'off',
    });
    const extraEnv = { RawBash_Tools_Precedence: ' PREPEND ', rawbash_tools_dir: 'dir ' };
    assert.deepEqual(createShellEnv(base, { ...disabled, extraEnv }), {
        Path: base.Path, SystemRoot: base.SystemRoot,
        RAWBASH_TOOLS_PRECEDENCE: 'prepend', RAWBASH_TOOLS_DIR: 'dir ',
    });
    for (const PATH of [undefined, '']) {
        assert.equal(createShellEnv({ PATH }, options).PATH, PATH);
    }
});

await test('exec: empty native overrides stay off and invalid inputs reject', async () => {
    const options = { bashPath: HOST_BASH, includeTools: false };
    for (const value of [null, undefined, '', '  ']) {
        const res = await exec('printf "%s" "$RAWBASH_TOOLS_PRECEDENCE"', {
            ...options, env: { RAWBASH_TOOLS_PRECEDENCE: value },
        });
        assert.equal(res.stdout, 'off');
    }
    await assert.rejects(exec(':', { ...options, env: { rawbash_tools_precedence: 'append' } }), RangeError);
    await assert.rejects(exec(':', { bashPath: HOST_BASH, toolsDir: 'README.md' }), /not a directory/);
});

await test('MCP separates enablement from order and respects options.env', () => {
    const previous = process.env.RAWBASH_TOOLS_PRECEDENCE;
    try {
        process.env.RAWBASH_TOOLS_PRECEDENCE = 'off';
        const defaults = { includeTools: true, toolsPrecedence: 'before-system32' };
        assert.deepEqual(resolveMcpToolsPolicy(), { ...defaults, includeTools: false });
        assert.deepEqual(resolveMcpToolsPolicy({ toolsPrecedence: 'tools-first' }), defaults);
        assert.deepEqual(resolveMcpToolsPolicy({ env: {} }), defaults);
        for (const mode of ['', 'invalid', 'tools-first', 'before-system32', 'prepend', 'append']) {
            const env = { rawbash_tools_precedence: mode };
            assert.deepEqual(resolveMcpToolsPolicy({ env }), {
                ...defaults, toolsPrecedence: ['prepend', 'append'].includes(mode) ? mode : defaults.toolsPrecedence,
            });
        }
        assert.throws(() => resolveMcpToolsPolicy({ toolsPrecedence: 'invalid' }), RangeError);
    } finally {
        if (previous === undefined) delete process.env.RAWBASH_TOOLS_PRECEDENCE;
        else process.env.RAWBASH_TOOLS_PRECEDENCE = previous;
    }
});

await test('MCP CLI: off skips cache, --tools-first exposes expansion errors', () => {
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'rawbash-mcp-off-'));
    try {
        for (const exe of ['bash.exe', 'bwtools.exe']) fs.writeFileSync(path.join(tmp, exe), 'stub');
        const run = (...args) => spawnSync(process.execPath, [
            'packages/rawbash/bin/rawbash.js', 'mcp', '--from', tmp, ...args,
        ], {
            env: { ...process.env, LOCALAPPDATA: tmp, RAWBASH_TOOLS_PRECEDENCE: 'off', RAWBASH_NO_UPDATE_CHECK: '1' },
            encoding: 'utf8', input: '', timeout: 5000,
        });
        const disabled = run();
        assert.equal(disabled.status, 0, disabled.stderr);
        assert.equal(fs.existsSync(path.join(tmp, 'rawbash', 'sdk-cache')), false);
        const enabled = run('--tools-first');
        assert.notEqual(enabled.status, 0);
        assert.match(enabled.stderr, /bwtools|spawnSync|EINVAL|ENOEXEC|EACCES/);
    } finally {
        fs.rmSync(tmp, { recursive: true, force: true });
    }
});

function mcpPath(bashPath, toolsDir, PATH, mode, toolsPrecedence) {
    const script = `
        import { startMcpServer } from './packages/rawbash/lib/mcp.js';
        const options = JSON.parse(process.argv[1]);
        startMcpServer(options);
    `;
    const env = { PATH, SystemRoot: process.env.SystemRoot, RAWBASH_TOOLS_PRECEDENCE: mode };
    const opts = JSON.stringify({ bashPath, toolsDir, env, toolsPrecedence });
    const request = {
        jsonrpc: '2.0', id: 1, method: 'tools/call',
        params: { name: 'bash', arguments: { command: 'printf "%s" "$PATH"' } },
    };
    const child = spawnSync(process.execPath, ['--input-type=module', '-e', script, opts], {
        env: { ...process.env, RAWBASH_NO_UPDATE_CHECK: '1', RAWBASH_TOOLS_PRECEDENCE: 'off' },
        input: JSON.stringify(request) + '\n', encoding: 'utf8', timeout: 5000,
    });
    assert.equal(child.status, 0, child.stderr);
    const { result } = JSON.parse(child.stdout);
    assert.equal(result.isError, false, result.content[0].text);
    return result.content[0].text;
}

await test('MCP tools/call: effective PATH follows options.env and explicit mode', () => {
    const tools = os.tmpdir();
    const sep = path.delimiter;
    const sys = process.platform === 'win32' ? path.join(process.env.SystemRoot, 'System32') : '/bin';
    const raw = ['first', sys, 'last'].join(sep);
    const expected = process.platform === 'win32' ? ['first', tools, sys, 'last'].join(sep) : raw + sep + tools;
    assert.equal(mcpPath(HOST_BASH, tools, raw), expected);
    assert.equal(mcpPath(HOST_BASH, tools, raw, 'off'), raw);
    assert.equal(mcpPath(HOST_BASH, tools, raw, 'prepend'), tools + sep + raw);
    assert.equal(mcpPath(HOST_BASH, tools, raw, 'prepend', 'append'), raw + sep + tools);
});

await testBuilt('exec: LF and CRLF continuations join words across lines', async () => {
    for (const newline of ['\n', '\r\n']) {
        const res = await exec(['printf "%s" a\\', 'b "c\\', 'd"'].join(newline), {
            bashPath: BUILT_BASH, includeTools: false,
        });
        assert.equal(res.stdout, 'abcd');
    }
});

if (process.platform === 'win32') {
    await testBuilt('distribution layout: native default and SDK/MCP order agree without double insertion', async () => {
        const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'rawbash-layout-'));
        try {
            const bashPath = path.join(tmp, 'bin', 'bash.exe');
            const toolsDir = path.join(tmp, 'tools');
            fs.mkdirSync(path.dirname(bashPath));
            fs.mkdirSync(toolsDir);
            fs.copyFileSync(BUILT_BASH, bashPath);
            for (const name of ['find', 'sort', 'timeout']) fs.copyFileSync(BUILT_BASH, path.join(toolsDir, name + '.exe'));
            const sys = path.join(process.env.SystemRoot, 'System32');
            const PATH = `first;${sys};last`;
            const expected = `first;${toolsDir};${sys};last`;
            const baseEnv = filterEnv(process.env, { envPolicy: 'allowlist', extraEnv: { PATH } });
            const cmd = 'printf "%s" "$PATH"';
            const native = spawnSync(bashPath, ['-c', cmd], { env: baseEnv, encoding: 'utf8' });
            assert.equal(native.stdout, expected, native.stderr);
            for (const [options, output] of [
                [{}, expected], [{ includeTools: false }, PATH], [{ toolsPrecedence: 'append' }, PATH + ';' + toolsDir],
                [{ toolsPrecedence: 'prepend' }, toolsDir + ';' + PATH],
            ]) {
                const res = await exec(cmd, { bashPath, toolsDir, baseEnv, ...options });
                assert.equal(res.stdout, output);
            }
            assert.equal(mcpPath(bashPath, toolsDir, PATH, 'prepend', 'append'), PATH + ';' + toolsDir);
            assert.equal(mcpPath(bashPath, undefined, PATH), expected);
            assert.equal(mcpPath(bashPath, undefined, PATH, 'off'), PATH);
            assert.equal(mcpPath(bashPath, undefined, PATH, 'off', 'before-system32'), expected);
        } finally {
            fs.rmSync(tmp, { recursive: true, force: true });
        }
    });
}

await test('reorderPathForTools: before-system32 inserts before System32 with quotes/case/slashes', () => {
    const winEnv = { SystemRoot: 'C:\\Windows' };
    const tools = 'C:\\Users\\dev\\AppData\\Local\\rawbash\\tools';
    const raw = 'C:\\Bin;;"c:/windows/system32/";C:\\Other;' + tools;
    const out = reorderPathForTools(raw, tools, 'before-system32', { platform: 'win32', env: winEnv });
    assert.equal(out, `C:\\Bin;;${tools};"c:/windows/system32/";C:\\Other`);
});

await test('reorderPathForTools: before-system32 matches literal %SystemRoot%\\System32 and %WINDIR%\\System32', () => {
    const winEnv = { SystemRoot: 'D:\\Win' };
    const tools = 'D:\\rawbash\\tools';
    const out1 = reorderPathForTools('D:\\A;%SystemRoot%\\System32;D:\\B', tools, 'before-system32', {
        platform: 'win32',
        env: winEnv,
    });
    assert.equal(out1, 'D:\\A;D:\\rawbash\\tools;%SystemRoot%\\System32;D:\\B');

    const out2 = reorderPathForTools('D:\\A;%WINDIR%/system32/;D:\\B', tools, 'before-system32', {
        platform: 'win32',
        env: winEnv,
    });
    assert.equal(out2, 'D:\\A;D:\\rawbash\\tools;%WINDIR%/system32/;D:\\B');
});

await test('reorderPathForTools: before-system32 falls back to append when System32 absent', () => {
    const out = reorderPathForTools('C:\\A;C:\\B', 'C:\\tools', 'before-system32', {
        platform: 'win32',
        env: { SystemRoot: 'C:\\Windows' },
    });
    assert.equal(out, 'C:\\A;C:\\B;C:\\tools');
});

await test('reorderPathForTools: prepend moves existing toolsDir to front and dedupes', () => {
    const out = reorderPathForTools('C:\\A;C:\\tools;C:\\B;c:/tools/', 'C:\\tools', 'prepend', {
        platform: 'win32',
        env: { SystemRoot: 'C:\\Windows' },
    });
    assert.equal(out, 'C:\\tools;C:\\A;C:\\B');
});

await test('reorderPathForTools: append keeps existing position and preserves empty entries', () => {
    const raw = 'C:\\A;;C:\\tools;C:\\B';
    assert.equal(reorderPathForTools(raw, 'C:\\tools', 'append', { platform: 'win32' }), raw);
    assert.equal(
        reorderPathForTools('C:\\A;;C:\\B', 'C:\\tools', 'append', { platform: 'win32' }),
        'C:\\A;;C:\\B;C:\\tools'
    );
});

await test('filterEnv: allowlist strips secrets and deduplicates Windows case-insensitive keys', () => {
    const base = {
        Path: 'C:\\Windows\\System32',
        PATH: 'C:\\Windows\\System32;C:\\Extra',
        SystemRoot: 'C:\\Windows',
        OPENAI_API_KEY: 'sk-secret',
        CUSTOM_TOKEN: 'keep-me',
    };
    const filtered = filterEnv(base, {
        envPolicy: 'allowlist',
        allowEnv: ['custom_token'],
        extraEnv: { path: 'C:\\Override', NEW_VAR: '1' },
        platform: 'win32',
    });
    assert.equal(filtered.OPENAI_API_KEY, undefined);
    assert.equal(filtered.CUSTOM_TOKEN, 'keep-me');
    assert.equal(filtered.NEW_VAR, '1');
    const pathKeys = Object.keys(filtered).filter((k) => k.toLowerCase() === 'path');
    assert.equal(pathKeys.length, 1);
    assert.equal(filtered[pathKeys[0]], 'C:\\Override');
    assert.ok(DEFAULT_ALLOWLIST_WIN32.includes('SYSTEMROOT'));
});

await test('Electron ASAR path rewrite only rewrites complete .asar segments', () => {
    assert.equal(hasAsarArchiveSegment('/app/resources/app.asar/node_modules/@rawbash/win32-x64/bin'), true);
    assert.equal(hasAsarArchiveSegment('C:\\App\\resources\\app.asar\\bin\\bash.exe'), true);
    assert.equal(hasAsarArchiveSegment('/app/foo.asar.backup/bin'), false);
    assert.equal(hasAsarArchiveSegment('/app/app.asar.unpacked/bin'), false);

    assert.equal(
        resolveUnpackedPath('/app/resources/app.asar/node_modules/@rawbash/win32-x64/bin/bash.exe'),
        '/app/resources/app.asar.unpacked/node_modules/@rawbash/win32-x64/bin/bash.exe'
    );
    assert.equal(
        resolveUnpackedPath('C:\\App\\resources\\app.asar\\bin\\bash.exe'),
        'C:\\App\\resources\\app.asar.unpacked\\bin\\bash.exe'
    );
    assert.equal(resolveUnpackedPath('/app/foo.asar.backup/bin'), '/app/foo.asar.backup/bin');

    const tmpAsarRoot = fs.mkdtempSync(path.join(os.tmpdir(), 'rawbash-asar-test-'));
    try {
        const fakeAsarDir = path.join(tmpAsarRoot, 'app.asar', 'bin');
        assert.throws(
            () => resolveBinaries({ fromDir: fakeAsarDir }),
            /Electron ASAR archive.*asarUnpack/i
        );
        const unpackedDir = path.join(tmpAsarRoot, 'app.asar.unpacked', 'bin');
        fs.mkdirSync(unpackedDir, { recursive: true });
        fs.writeFileSync(path.join(unpackedDir, 'bash.exe'), 'dummy');
        const resolved = resolveBinaries({ fromDir: fakeAsarDir });
        assert.equal(resolved.bashPath, path.join(unpackedDir, 'bash.exe'));
    } finally {
        fs.rmSync(tmpAsarRoot, { recursive: true, force: true });
    }
});

await test('tryResolveSkillPath and top-level skillPath work without throwing', () => {
    assert.equal(typeof skillPath, 'string');
    assert.equal(skillPath, tryResolveSkillPath());
    assert.ok(fs.existsSync(skillPath));
});

await test('resolveSkillTargets detects ~/.gemini, ~/.gemini/antigravity, and ~/.gemini/config', () => {
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'rawbash-skills-'));
    try {
        fs.mkdirSync(path.join(tmp, '.gemini', 'config'), { recursive: true });
        const targets = resolveSkillTargets({ homeDir: tmp });
        assert.ok(targets.includes(path.join(tmp, '.agents', 'skills', 'rawbash')));
        assert.ok(targets.includes(path.join(tmp, '.gemini', 'skills', 'rawbash')));
        assert.ok(targets.includes(path.join(tmp, '.gemini', 'config', 'skills', 'rawbash')));
        assert.equal(targets.includes(path.join(tmp, '.gemini', 'antigravity', 'skills', 'rawbash')), false);
        assert.equal(targets.includes(path.join(tmp, '.claude', 'skills', 'rawbash')), false);
    } finally {
        fs.rmSync(tmp, { recursive: true, force: true });
    }
});

await test('ensureToolsDir refuses to delete non-empty caller-owned directory', async () => {
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'rawbash-owned-dir-'));
    try {
        const fakeBwtools = path.join(tmp, 'bwtools.exe');
        fs.writeFileSync(fakeBwtools, 'stub');
        const callerDir = path.join(tmp, 'important-user-data');
        fs.mkdirSync(callerDir);
        const sentinel = path.join(callerDir, 'do-not-delete.txt');
        fs.writeFileSync(sentinel, 'precious');

        assert.throws(
            () => ensureToolsDir(callerDir, { bwtoolsPath: fakeBwtools }),
            /refusing to delete caller-owned directory/i
        );
        assert.ok(fs.existsSync(sentinel), 'sync ensureToolsDir must not delete caller file');

        await assert.rejects(
            () => ensureToolsDirAsync(callerDir, { bwtoolsPath: fakeBwtools }),
            /refusing to delete caller-owned directory/i
        );
        assert.ok(fs.existsSync(sentinel), 'async ensureToolsDirAsync must not delete caller file');
    } finally {
        fs.rmSync(tmp, { recursive: true, force: true });
    }
});

await test('createShellEnv supports toolsPrecedence and envPolicy', () => {
    const env = createShellEnv(
        {
            PATH: 'C:\\Windows\\System32;C:\\Other',
            SystemRoot: 'C:\\Windows',
            SECRET_API_KEY: 'hidden',
        },
        {
            platform: 'win32',
            toolsDir: 'C:\\rawbash\\tools',
            toolsPrecedence: 'before-system32',
            envPolicy: 'allowlist',
        }
    );
    assert.equal(env.SECRET_API_KEY, undefined);
    assert.equal(env.PATH, 'C:\\rawbash\\tools;C:\\Windows\\System32;C:\\Other');
});

await test('exec: basic stdout, stderr, durationMs, and default allowlist isolation', async () => {
    const res = await exec('printf "hello:%s:%s" "$MY_SECRET" "$ALLOWED_VAR"; printf "err" >&2', {
        bashPath: HOST_BASH,
        includeTools: false,
        baseEnv: { ...process.env, MY_SECRET: 'top-secret', ALLOWED_VAR: 'ok-val' },
        allowEnv: ['ALLOWED_VAR'],
        env: { EXTRA_OK: 'yes' },
    });
    assert.equal(res.exitCode, 0);
    assert.equal(res.stdout, 'hello::ok-val');
    assert.equal(res.stderr, 'err');
    assert.equal(res.timedOut, false);
    assert.equal(res.cancelled, false);
    assert.equal(res.truncated, false);
    assert.equal(typeof res.durationMs, 'number');
});

await test('exec: real exit 124 and exit 130 are NOT misclassified as timeout/cancel', async () => {
    const r124 = await exec('exit 124', { bashPath: HOST_BASH, includeTools: false });
    assert.equal(r124.exitCode, 124);
    assert.equal(r124.timedOut, false);
    assert.equal(r124.cancelled, false);

    const r130 = await exec('exit 130', { bashPath: HOST_BASH, includeTools: false });
    assert.equal(r130.exitCode, 130);
    assert.equal(r130.timedOut, false);
    assert.equal(r130.cancelled, false);
});

await test('exec: timeout kills process tree and sets exitCode=null, timedOut=true', async () => {
    const res = await exec(`"${NODE_BIN_POSIX}" -e "setTimeout(() => {}, 10000)"`, {
        bashPath: HOST_BASH,
        includeTools: false,
        timeoutMs: 250,
    });
    assert.equal(res.timedOut, true);
    assert.equal(res.cancelled, false);
    assert.equal(res.exitCode, null);
    assert.equal(res.cleanupTimedOut, false);
});

await test('exec: already-aborted AbortSignal returns cancelled without spawning', async () => {
    const tmpMarker = path.join(os.tmpdir(), `rawbash-aborted-${process.pid}-${Date.now()}`);
    const ac = new AbortController();
    ac.abort();
    const res = await exec(`printf x > "${tmpMarker.replace(/\\/g, '/')}"`, {
        bashPath: HOST_BASH,
        includeTools: false,
        signal: ac.signal,
    });
    assert.equal(res.cancelled, true);
    assert.equal(res.timedOut, false);
    assert.equal(res.exitCode, null);
    assert.equal(fs.existsSync(tmpMarker), false);
});

await test('exec: AbortSignal cancels running process tree and waits for close', async () => {
    const ac = new AbortController();
    setTimeout(() => ac.abort(), 250);
    const res = await exec(`"${NODE_BIN_POSIX}" -e "setTimeout(() => {}, 10000)"`, {
        bashPath: HOST_BASH,
        includeTools: false,
        signal: ac.signal,
    });
    assert.equal(res.cancelled, true);
    assert.equal(res.timedOut, false);
    assert.equal(res.exitCode, null);
    assert.equal(res.cleanupTimedOut, false);
});

await test('exec: shared maxOutputBytes budget applies to buffered output and streaming callbacks', async () => {
    let streamedBytes = 0;
    const res = await exec(
        `"${NODE_BIN_POSIX}" -e "process.stdout.write('A'.repeat(4096)); process.stderr.write('B'.repeat(4096))"`,
        {
            bashPath: HOST_BASH,
            includeTools: false,
            maxOutputBytes: 1024,
            onStdout: (chunk) => {
                assert.ok(Buffer.isBuffer(chunk));
                streamedBytes += chunk.length;
            },
            onStderr: (chunk) => {
                assert.ok(Buffer.isBuffer(chunk));
                streamedBytes += chunk.length;
            },
        }
    );
    assert.equal(res.exitCode, 0);
    assert.equal(res.truncated, true);
    const totalBuffered = Buffer.byteLength(res.stdout) + Buffer.byteLength(res.stderr);
    assert.equal(totalBuffered, 1024);
    assert.equal(streamedBytes, 1024);
});

await test('exec: explicit nonexistent bashPath rejects instead of falling back to PATH', async () => {
    await assert.rejects(
        () => exec('echo hi', { bashPath: '/nonexistent/path/to/rawbash', includeTools: false }),
        /Explicit bashPath does not exist/i
    );
});

await test('exec: nonexistent cwd rejects cleanly', async () => {
    await assert.rejects(
        () => exec('echo hi', { bashPath: HOST_BASH, includeTools: false, cwd: '/nonexistent/rawbash/dir' }),
        /Working directory does not exist/i
    );
});

await testBuilt('exec: relative explicit bashPath is pinned before switching cwd', async () => {
    const rawRel = path.relative(process.cwd(), BUILT_BASH);
    const origCwd = process.cwd();
    const targetCwd = os.tmpdir();
    try {
        let relBash;
        if (path.isAbsolute(rawRel)) {
            process.chdir(path.dirname(BUILT_BASH));
            relBash = `.${path.sep}${path.basename(BUILT_BASH)}`;
        } else {
            relBash = `.${path.sep}${rawRel}`;
        }
        const res = await exec('pwd', {
            bashPath: relBash,
            includeTools: false,
            cwd: targetCwd,
        });
        assert.equal(res.exitCode, 0);
        assert.equal(
            fs.realpathSync(res.stdout.trim()).toLowerCase(),
            fs.realpathSync(targetCwd).toLowerCase()
        );
    } finally {
        process.chdir(origCwd);
    }
});

await testBuilt('exec: inherited RAWBASH_TOOLS_PRECEDENCE does not override SDK toolsPrecedence', async () => {
    const fakePath = process.platform === 'win32'
        ? 'C:\\Windows\\System32;C:\\Other'
        : '/usr/bin:/bin';
    const fakeTools = process.platform === 'win32' ? os.tmpdir() : '/bin';
    const res = await exec('printf "%s" "$PATH"', {
        bashPath: BUILT_BASH,
        includeTools: false,
        envPolicy: 'inherit',
        baseEnv: {
            ...process.env,
            PATH: fakePath,
            RAWBASH_TOOLS_PRECEDENCE: 'prepend',
            RAWBASH_TOOLS_DIR: fakeTools,
        },
        toolsPrecedence: 'before-system32',
    });
    assert.equal(res.exitCode, 0);
    assert.equal(res.stdout, fakePath);
});

await test('exec: bwtools expansion failure rejects instead of silently running command', async () => {
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'rawbash-bad-tools-'));
    try {
        fs.writeFileSync(path.join(tmp, 'bash.exe'), 'stub');
        fs.writeFileSync(path.join(tmp, 'bwtools.exe'), 'not-a-valid-executable');
        await assert.rejects(
            () => exec('echo should-not-run', { fromDir: tmp, toolsPrecedence: 'before-system32' }),
            /.+/
        );
    } finally {
        fs.rmSync(tmp, { recursive: true, force: true });
    }
});

await testBuilt('rawbash CLI: relative RAWBASH_TOOLS_DIR is pinned to startup cwd before cd', async () => {
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'rawbash-rel-tools-'));
    try {
        const relTools = path.join(tmp, 'mytools');
        fs.mkdirSync(relTools);
        const targetDir = os.tmpdir().replace(/\\/g, '/');
        const initialPath = process.platform === 'win32'
            ? 'C:\\Windows\\System32;C:\\Other'
            : '/usr/bin:/bin';
        const res = await exec(`cd "${targetDir}" && printf "%s" "$PATH"`, {
            bashPath: BUILT_BASH,
            includeTools: false,
            cwd: tmp,
            envPolicy: 'inherit',
            env: {
                PATH: initialPath,
                RAWBASH_TOOLS_PRECEDENCE: 'prepend',
                RAWBASH_TOOLS_DIR: 'mytools',
            },
        });
        assert.equal(res.exitCode, 0);
        const firstEntry = res.stdout.split(path.delimiter)[0];
        assert.equal(path.isAbsolute(firstEntry), true);
        assert.equal(
            fs.realpathSync(firstEntry).toLowerCase(),
            fs.realpathSync(relTools).toLowerCase()
        );
    } finally {
        fs.rmSync(tmp, { recursive: true, force: true });
    }
});

await test('MCP server: initialize, tools/call, unknown cancel ignored, and concurrency limit enforced', async () => {
    const mcpEntry = path.resolve('packages/rawbash/lib/mcp.js');
    const child = spawn(process.execPath, [mcpEntry, '--bash', HOST_BASH, '--max-concurrent', '1'], {
        stdio: ['pipe', 'pipe', 'pipe'],
        env: { ...process.env, RAWBASH_NO_UPDATE_CHECK: '1' },
    });

    const responses = new Map();
    const waiters = new Map();
    let buf = '';
    child.stdout.on('data', (chunk) => {
        buf += chunk.toString('utf8');
        let idx;
        while ((idx = buf.indexOf('\n')) >= 0) {
            const line = buf.slice(0, idx).trim();
            buf = buf.slice(idx + 1);
            if (!line) continue;
            const msg = JSON.parse(line);
            if (msg.id !== undefined) {
                responses.set(msg.id, msg);
                const w = waiters.get(msg.id);
                if (w) {
                    waiters.delete(msg.id);
                    w(msg);
                }
            }
        }
    });

    const waitFor = (id) => {
        if (responses.has(id)) return Promise.resolve(responses.get(id));
        return new Promise((resolve) => waiters.set(id, resolve));
    };
    const send = (obj) => child.stdin.write(`${JSON.stringify(obj)}\n`);

    const pkgVersion = JSON.parse(fs.readFileSync(path.resolve('packages/rawbash/package.json'), 'utf8')).version;
    send({ jsonrpc: '2.0', id: 1, method: 'initialize', params: { protocolVersion: '2025-03-26' } });
    const initResp = await waitFor(1);
    assert.equal(initResp.result.serverInfo.version, pkgVersion);

    // Unknown cancel ID must be ignored without blocking future reuse of same ID or crashing.
    send({ jsonrpc: '2.0', method: 'notifications/cancelled', params: { requestId: 999 } });

    send({
        jsonrpc: '2.0',
        id: 2,
        method: 'tools/call',
        params: { name: 'bash', arguments: { command: `"${NODE_BIN_POSIX}" -e "setTimeout(() => {}, 5000)"` } },
    });
    send({ jsonrpc: '2.0', id: 3, method: 'tools/call', params: { name: 'bash', arguments: { command: 'echo second' } } });

    const r3 = await waitFor(3);
    assert.equal(r3.result.isError, true);
    assert.match(r3.result.content[0].text, /Too many concurrent tool calls/i);

    send({ jsonrpc: '2.0', method: 'notifications/cancelled', params: { requestId: 2 } });
    const r2 = await waitFor(2);
    assert.equal(r2.result.isError, true);
    assert.match(r2.result.content[0].text, /cancelled by client/i);

    // After id 2 freed the slot, id 999 should succeed normally (was not poisoned by stale cancel).
    send({ jsonrpc: '2.0', id: 999, method: 'tools/call', params: { name: 'bash', arguments: { command: 'echo ok-999' } } });
    const r999 = await waitFor(999);
    assert.equal(r999.result.isError, false);
    assert.equal(r999.result.content[0].text, 'ok-999');

    child.stdin.end();
    await new Promise((resolve) => child.on('close', resolve));
});

if (!process.exitCode) {
    console.log(`All ${passed} SDK & MCP tests passed!`);
}
