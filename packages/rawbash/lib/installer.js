import crypto from 'node:crypto';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { spawn, spawnSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';
import { DEFAULT_TOOLS_PRECEDENCE, applyNativeToolsPolicy, filterEnv, findPathKey, reorderPathForTools } from './env.js';
import { resolveBinaries, resolveSkillPath } from './platform.js';
import {
    DEFAULT_REPO,
    checkForUpdate,
    compareSemver,
    downloadAndVerifyReleaseZip,
    fetchRelease,
    normalizeVersion,
    updateCachePath,
    writeUpdateCache,
} from './update.js';

export const BWTOOLS_APPLETS = [
    'awk', 'base64', 'basename', 'cat', 'cp', 'cut', 'date', 'diff', 'dirname', 'env',
    'find', 'grep', 'head', 'ln', 'ls', 'mkdir', 'mktemp', 'mv', 'realpath', 'rm',
    'rmdir', 'sed', 'seq', 'sha256sum', 'sleep', 'sort', 'stat', 'tail', 'tee',
    'timeout', 'touch', 'tr', 'uniq', 'wc', 'which', 'xargs',
];

export function defaultPrefix() {
    const localAppData = process.env.LOCALAPPDATA || path.join(os.homedir(), 'AppData', 'Local');
    return path.join(localAppData, 'rawbash');
}

function normalizePathEntry(p) {
    if (!p) return '';
    let s = p.trim();
    if (s.length > 3) s = s.replace(/[\\/]+$/, '');
    return s;
}

export function resolveSkillTargets(options = {}) {
    const homeDir = options.homeDir || process.env.USERPROFILE || os.homedir();
    const extraSkillDirs = options.extraSkillDirs || [];
    const seen = new Set();
    const targets = [];

    const add = (dirPath) => {
        const norm = normalizePathEntry(dirPath);
        if (!norm) return;
        const key = process.platform === 'win32' ? norm.toLowerCase() : norm;
        if (!seen.has(key)) {
            seen.add(key);
            targets.push(norm);
        }
    };

    // Universal cross-agent global skill directory
    add(path.join(homeDir, '.agents', 'skills', 'rawbash'));

    // Auto-detect installed agent homes without creating unused top-level dotdirs
    const knownAgents = [
        ['.claude', path.join('.claude', 'skills', 'rawbash')],
        ['.codex', path.join('.codex', 'skills', 'rawbash')],
        ['.cursor', path.join('.cursor', 'skills', 'rawbash')],
        ['.gemini', path.join('.gemini', 'skills', 'rawbash')],
        [path.join('.gemini', 'antigravity'), path.join('.gemini', 'antigravity', 'skills', 'rawbash')],
        [path.join('.gemini', 'config'), path.join('.gemini', 'config', 'skills', 'rawbash')],
    ];
    for (const [parentRel, targetRel] of knownAgents) {
        if (fs.existsSync(path.join(homeDir, parentRel))) {
            add(path.join(homeDir, targetRel));
        }
    }

    for (const extra of extraSkillDirs) {
        if (!extra || !extra.trim()) continue;
        const resolved = path.resolve(extra);
        const leaf = path.basename(resolved).toLowerCase();
        add(leaf === 'rawbash' ? resolved : path.join(resolved, 'rawbash'));
    }

    return targets;
}

function runPowerShell(script, extraEnv = {}) {
    const encoded = Buffer.from(script, 'utf16le').toString('base64');
    const res = spawnSync(
        'powershell.exe',
        ['-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-EncodedCommand', encoded],
        {
            encoding: 'utf8',
            env: { ...process.env, ...extraEnv },
            windowsHide: true,
        }
    );
    if (res.error) throw res.error;
    if (res.status !== 0) {
        throw new Error(`PowerShell failed (exit ${res.status}): ${(res.stderr || res.stdout || '').trim()}`);
    }
    return (res.stdout || '').trim();
}

export function readWindowsUserPath() {
    if (process.platform !== 'win32') return [];
    const script = `
$ErrorActionPreference = 'Stop'
$key = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('Environment', $false)
if (-not $key) { exit 0 }
try {
    $raw = [string]$key.GetValue('Path', '', [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
    [Console]::Out.Write($raw)
} finally {
    $key.Close()
}
`;
    const raw = runPowerShell(script);
    return raw ? raw.split(';').map((s) => s.trim()).filter(Boolean) : [];
}

export function updateWindowsUserPath({ addFront = [], addBack = [], remove = [] }) {
    if (process.platform !== 'win32') return;
    const script = `
$ErrorActionPreference = 'Stop'
function Norm([string]$p) {
    if ([string]::IsNullOrWhiteSpace($p)) { return '' }
    $t = $p.Trim()
    if ($t.Length -gt 3) { $t = $t.TrimEnd('\\', '/') }
    return $t
}
$front = @(($env:BW_PATH_FRONT -split ';') | ForEach-Object { Norm $_ } | Where-Object { $_ })
$back  = @(($env:BW_PATH_BACK  -split ';') | ForEach-Object { Norm $_ } | Where-Object { $_ })
$dropList = @(($env:BW_PATH_REMOVE -split ';') | ForEach-Object { Norm $_ } | Where-Object { $_ })

$key = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('Environment', $true)
if (-not $key) { $key = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey('Environment') }
try {
    $raw = [string]$key.GetValue('Path', '', [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
    $kind = [Microsoft.Win32.RegistryValueKind]::ExpandString
    try { $kind = $key.GetValueKind('Path') } catch { $kind = [Microsoft.Win32.RegistryValueKind]::ExpandString }

    $drop = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
    foreach ($x in ($dropList + $front + $back)) { [void]$drop.Add($x) }

    $kept = New-Object 'System.Collections.Generic.List[string]'
    foreach ($entry in ($raw -split ';')) {
        $n = Norm $entry
        if ($n -and -not $drop.Contains($n)) { $kept.Add($entry.Trim()) }
    }

    $final = New-Object 'System.Collections.Generic.List[string]'
    foreach ($x in $front) { $final.Add($x) }
    foreach ($x in $kept)  { $final.Add($x) }
    foreach ($x in $back)  { $final.Add($x) }
    $newValue = ($final -join ';')
    if ($raw.EndsWith(';') -and $newValue -and -not $newValue.EndsWith(';')) { $newValue += ';' }
    $key.SetValue('Path', $newValue, $kind)
} finally {
    $key.Close()
}
try {
    Add-Type -Namespace 'RawBashNpmNative' -Name 'User32' -MemberDefinition @'
[System.Runtime.InteropServices.DllImport("user32.dll", SetLastError = true, CharSet = System.Runtime.InteropServices.CharSet.Unicode)]
public static extern System.IntPtr SendMessageTimeoutW(
    System.IntPtr hWnd, uint Msg, System.UIntPtr wParam, string lParam,
    uint fuFlags, uint uTimeout, out System.UIntPtr lpdwResult);
'@
    $r = [System.UIntPtr]::Zero
    [void][RawBashNpmNative.User32]::SendMessageTimeoutW(
        [System.IntPtr]0xffff, 0x001A, [System.UIntPtr]::Zero, 'Environment', 0x0002, 5000, [ref]$r)
} catch {}
`;
    runPowerShell(script, {
        BW_PATH_FRONT: addFront.join(';'),
        BW_PATH_BACK: addBack.join(';'),
        BW_PATH_REMOVE: remove.join(';'),
    });
}

const BWTOOLS_HASH_CACHE = new Map();
const IN_FLIGHT_TOOLS_EXPANSION = new Map();
const MCP_BUNDLE_FILES = ['mcp.js', 'exec.js', 'env.js', 'platform.js', 'installer.js', 'update.js'];

function hashFilePrefix12(filePath) {
    const stat = fs.statSync(filePath);
    const cached = BWTOOLS_HASH_CACHE.get(filePath);
    if (cached && cached.size === stat.size && cached.mtimeMs === stat.mtimeMs) {
        return cached.hash;
    }
    const buf = fs.readFileSync(filePath);
    const hash = crypto.createHash('sha256').update(buf).digest('hex').slice(0, 12);
    BWTOOLS_HASH_CACHE.set(filePath, { size: stat.size, mtimeMs: stat.mtimeMs, hash });
    return hash;
}

function hasAllApplets(dir) {
    return BWTOOLS_APPLETS.every((a) => fs.existsSync(path.join(dir, `${a}.exe`)));
}

function ensureWritableParent(dirPath) {
    const parent = path.dirname(dirPath);
    fs.mkdirSync(parent, { recursive: true });
    const probe = path.join(parent, `.probe.${process.pid}.${crypto.randomBytes(3).toString('hex')}`);
    fs.writeFileSync(probe, '');
    fs.rmSync(probe, { force: true });
}

export function sdkToolsCacheDir(bwtoolsPath, options = {}) {
    const hash12 = hashFilePrefix12(bwtoolsPath);
    const cacheKey = `${process.platform}-${process.arch}-${hash12}`;
    const primaryRoot = options.cacheRoot
        ? path.resolve(options.cacheRoot)
        : path.join(defaultPrefix(), 'sdk-cache');
    const primaryDir = path.join(primaryRoot, cacheKey, 'tools');
    if (hasAllApplets(primaryDir)) {
        return primaryDir;
    }
    try {
        ensureWritableParent(primaryDir);
        return primaryDir;
    } catch (err) {
        if (!['EACCES', 'EPERM', 'EROFS'].includes(err.code)) {
            throw err;
        }
        const fallbackDir = path.join(os.tmpdir(), 'rawbash-sdk-cache', cacheKey, 'tools');
        fs.mkdirSync(path.dirname(fallbackDir), { recursive: true });
        return fallbackDir;
    }
}

function resolveBwtoolsForEnsure(options = {}) {
    if (options.bwtoolsPath) {
        const p = path.resolve(options.bwtoolsPath);
        if (!fs.existsSync(p)) {
            throw new Error(`bwtools.exe not found at '${p}'.`);
        }
        return p;
    }
    const { bwtoolsPath } = resolveBinaries(options);
    if (!bwtoolsPath) {
        throw new Error('bwtools.exe is not available.');
    }
    return bwtoolsPath;
}

function checkCallerOwnedTargetDir(dir, force) {
    if (!fs.existsSync(dir)) {
        return;
    }
    const stat = fs.statSync(dir);
    if (!stat.isDirectory()) {
        throw new Error(`Target tools path '${dir}' exists and is not a directory.`);
    }
    const entries = fs.readdirSync(dir);
    if (entries.length === 0) {
        return;
    }
    if (!force && hasAllApplets(dir)) {
        return;
    }
    throw new Error(
        `Target tools directory '${dir}' already exists and is not empty; ` +
        `refusing to delete caller-owned directory. Pass an empty/new directory or omit targetDir to use the managed SDK cache.`
    );
}

function finalizeStagedToolsDir(staging, dir, { isManagedCache, force }) {
    if (!hasAllApplets(staging)) {
        try { fs.rmSync(staging, { recursive: true, force: true }); } catch {}
        throw new Error(`bwtools.exe --install completed but did not produce all ${BWTOOLS_APPLETS.length} applets.`);
    }

    if (fs.existsSync(dir)) {
        if (isManagedCache && (force || !hasAllApplets(dir))) {
            const backup = `${dir}.${process.pid}.${crypto.randomBytes(3).toString('hex')}.old`;
            let movedOld = false;
            try {
                fs.renameSync(dir, backup);
                movedOld = true;
                fs.renameSync(staging, dir);
                try { fs.rmSync(backup, { recursive: true, force: true }); } catch {}
                return dir;
            } catch (err) {
                if (movedOld && fs.existsSync(backup) && !fs.existsSync(dir)) {
                    try { fs.renameSync(backup, dir); } catch {}
                }
                try { fs.rmSync(staging, { recursive: true, force: true }); } catch {}
                if (hasAllApplets(dir)) return dir;
                throw err;
            }
        }
        if (!isManagedCache) {
            // Caller passed an existing empty directory; remove empty placeholder before atomic rename.
            const entries = fs.readdirSync(dir);
            if (entries.length === 0) {
                fs.rmdirSync(dir);
            }
        }
    }

    try {
        fs.renameSync(staging, dir);
        return dir;
    } catch (err) {
        try { fs.rmSync(staging, { recursive: true, force: true }); } catch {}
        if (['EEXIST', 'ENOTEMPTY', 'EPERM', 'EACCES'].includes(err.code) && hasAllApplets(dir)) {
            return dir;
        }
        throw err;
    }
}

export function ensureToolsDir(targetDir, options = {}) {
    const bwtoolsPath = resolveBwtoolsForEnsure(options);
    const isManagedCache = !targetDir;
    const dir = isManagedCache ? sdkToolsCacheDir(bwtoolsPath, options) : path.resolve(targetDir);

    if (!options.force && hasAllApplets(dir)) {
        return dir;
    }
    if (!isManagedCache) {
        checkCallerOwnedTargetDir(dir, Boolean(options.force));
    }

    const parent = path.dirname(dir);
    fs.mkdirSync(parent, { recursive: true });
    const staging = path.join(parent, `tools.${process.pid}.${crypto.randomBytes(4).toString('hex')}.tmp`);
    try {
        const res = spawnSync(bwtoolsPath, ['--install', staging], {
            encoding: 'utf8',
            windowsHide: true,
        });
        if (res.error) throw res.error;
        if (res.status !== 0) {
            throw new Error(`bwtools.exe --install failed (exit ${res.status}): ${(res.stderr || '').trim()}`);
        }
        return finalizeStagedToolsDir(staging, dir, { isManagedCache, force: Boolean(options.force) });
    } catch (err) {
        try { fs.rmSync(staging, { recursive: true, force: true }); } catch {}
        throw err;
    }
}

function runBwtoolsInstallAsync(bwtoolsPath, staging) {
    return new Promise((resolve, reject) => {
        const child = spawn(bwtoolsPath, ['--install', staging], {
            stdio: ['ignore', 'ignore', 'pipe'],
            windowsHide: true,
        });
        const stderrChunks = [];
        child.stderr.on('data', (chunk) => stderrChunks.push(chunk));
        child.on('error', reject);
        child.on('close', (code) => {
            if (code === 0) {
                resolve();
            } else {
                const msg = Buffer.concat(stderrChunks).toString('utf8').trim();
                reject(new Error(`bwtools.exe --install failed (exit ${code}): ${msg}`));
            }
        });
    });
}

export async function ensureToolsDirAsync(targetDir, options = {}) {
    const bwtoolsPath = resolveBwtoolsForEnsure(options);
    const isManagedCache = !targetDir;
    const dir = isManagedCache ? sdkToolsCacheDir(bwtoolsPath, options) : path.resolve(targetDir);

    if (!options.force && hasAllApplets(dir)) {
        return dir;
    }
    if (!isManagedCache) {
        checkCallerOwnedTargetDir(dir, Boolean(options.force));
    }

    const flightKey = `${dir}:${options.force ? 'force' : 'normal'}`;
    const existing = IN_FLIGHT_TOOLS_EXPANSION.get(flightKey);
    if (existing) {
        return existing;
    }

    const promise = (async () => {
        const parent = path.dirname(dir);
        fs.mkdirSync(parent, { recursive: true });
        const staging = path.join(parent, `tools.${process.pid}.${crypto.randomBytes(4).toString('hex')}.tmp`);
        try {
            await runBwtoolsInstallAsync(bwtoolsPath, staging);
            return finalizeStagedToolsDir(staging, dir, { isManagedCache, force: Boolean(options.force) });
        } catch (err) {
            try { fs.rmSync(staging, { recursive: true, force: true }); } catch {}
            throw err;
        }
    })();

    IN_FLIGHT_TOOLS_EXPANSION.set(flightKey, promise);
    try {
        return await promise;
    } finally {
        IN_FLIGHT_TOOLS_EXPANSION.delete(flightKey);
    }
}

export function createShellEnv(baseEnv = process.env, options = {}) {
    const platform = options.platform || process.platform;
    const env = filterEnv(baseEnv, {
        envPolicy: options.envPolicy || 'inherit',
        allowEnv: options.allowEnv,
        extraEnv: options.extraEnv,
        platform,
    });
    applyNativeToolsPolicy(env, options.extraEnv);
    const pathKey = findPathKey(env, platform);
    if (options.includeTools === false || !env[pathKey]) return env;

    const toolsDir = options.toolsDir || ensureToolsDir(undefined, options);
    const precedence = options.toolsPrecedence ?? DEFAULT_TOOLS_PRECEDENCE;
    env[pathKey] = reorderPathForTools(env[pathKey], toolsDir, precedence, { platform, env });
    return env;
}

function cleanupOldFiles(dir) {
    if (!fs.existsSync(dir)) return;
    for (const entry of fs.readdirSync(dir)) {
        if (entry.endsWith('.old')) {
            try {
                fs.rmSync(path.join(dir, entry), { recursive: true, force: true });
            } catch {
                // Still held by an open process; will be cleaned on a future run.
            }
        }
    }
}

function replaceFileSafe(src, dst) {
    try {
        fs.copyFileSync(src, dst);
        return;
    } catch (err) {
        if (!['EBUSY', 'EPERM', 'EACCES'].includes(err.code) || !fs.existsSync(dst)) {
            throw err;
        }
    }
    const backup = `${dst}.${process.pid}.old`;
    try {
        if (fs.existsSync(backup)) fs.rmSync(backup, { force: true });
    } catch {}
    fs.renameSync(dst, backup);
    fs.copyFileSync(src, dst);
    try {
        fs.rmSync(backup, { force: true });
    } catch {
        // Running process still holds the renamed image; Windows frees it on exit.
    }
}

function replaceLinkSafe(target, linkPath) {
    try {
        if (fs.existsSync(linkPath)) fs.rmSync(linkPath, { force: true });
    } catch (err) {
        if (['EBUSY', 'EPERM', 'EACCES'].includes(err.code)) {
            const backup = `${linkPath}.${process.pid}.old`;
            fs.renameSync(linkPath, backup);
        } else {
            throw err;
        }
    }
    try {
        fs.linkSync(target, linkPath);
    } catch {
        replaceFileSafe(target, linkPath);
    }
}

function probeRawbashVersion(exePath) {
    if (!exePath || !fs.existsSync(exePath)) return null;
    const res = spawnSync(exePath, ['--version'], { encoding: 'utf8', windowsHide: true });
    if (res.status !== 0) return null;
    const out = `${res.stdout || ''} ${res.stderr || ''}`;
    const m = out.match(/rawbash\s+(\d+\.\d+\.\d+)/i);
    return m ? m[1] : null;
}

export function getInstalledVersion(options = {}) {
    const prefix = path.resolve(options.prefix || defaultPrefix());
    const rawbashExe = path.join(prefix, 'bin', 'rawbash.exe');
    const probed = probeRawbashVersion(rawbashExe);
    if (probed) return probed;
    const manifestPath = path.join(prefix, 'install-manifest.json');
    if (fs.existsSync(manifestPath)) {
        try {
            const m = JSON.parse(fs.readFileSync(manifestPath, 'utf8'));
            if (m && typeof m.version === 'string') return normalizeVersion(m.version);
        } catch {}
    }
    return null;
}

function resolveBundledInstallPs1() {
    const here = path.dirname(fileURLToPath(import.meta.url));
    const candidates = [
        path.resolve(here, '..', 'scripts', 'install.ps1'),
        path.resolve(here, '..', '..', '..', 'scripts', 'install.ps1'),
    ];
    for (const c of candidates) {
        if (fs.existsSync(c)) return c;
    }
    return null;
}

function expandToolsSafely(bwtoolsExe, toolsDir) {
    const parent = path.dirname(toolsDir);
    cleanupOldFiles(parent);
    const staging = `${toolsDir}.${process.pid}.new`;
    if (fs.existsSync(staging)) fs.rmSync(staging, { recursive: true, force: true });
    const res = spawnSync(bwtoolsExe, ['--install', staging], {
        encoding: 'utf8',
        windowsHide: true,
    });
    if (res.error) throw res.error;
    if (res.status !== 0) {
        try { fs.rmSync(staging, { recursive: true, force: true }); } catch {}
        throw new Error(`bwtools.exe --install failed (exit ${res.status}): ${(res.stderr || '').trim()}`);
    }
    let backup = null;
    if (fs.existsSync(toolsDir)) {
        backup = `${toolsDir}.${process.pid}.old`;
        try { if (fs.existsSync(backup)) fs.rmSync(backup, { recursive: true, force: true }); } catch {}
        fs.renameSync(toolsDir, backup);
    }
    try {
        fs.renameSync(staging, toolsDir);
    } catch (err) {
        if (backup && fs.existsSync(backup) && !fs.existsSync(toolsDir)) {
            try { fs.renameSync(backup, toolsDir); } catch {}
        }
        throw err;
    }
    if (backup) {
        try { fs.rmSync(backup, { recursive: true, force: true }); } catch {}
    }
}

export function install(options = {}) {
    if (process.platform !== 'win32') {
        throw new Error('rawbash install is only supported on Windows.');
    }

    const prefix = path.resolve(options.prefix || defaultPrefix());
    const binDir = path.join(prefix, 'bin');
    const toolsDir = path.join(prefix, 'tools');
    const manifestPath = path.join(prefix, 'install-manifest.json');
    const installTools = options.installTools !== false;
    const updatePath = options.updatePath !== false;
    const installSkill = options.installSkill !== false;

    const { bashPath: srcBash, bwtoolsPath: srcBwtools } = resolveBinaries({ fromDir: options.fromDir });
    if (installTools && !srcBwtools) {
        throw new Error('bwtools.exe not found; pass --no-tools or provide bwtools.exe.');
    }

    fs.mkdirSync(binDir, { recursive: true });
    cleanupOldFiles(binDir);
    const destRawbash = path.join(binDir, 'rawbash.exe');
    const destBash = path.join(binDir, 'bash.exe');
    const destBwtools = path.join(binDir, 'bwtools.exe');
    const mcpDir = path.join(prefix, 'mcp');
    const libDir = path.dirname(fileURLToPath(import.meta.url));
    const mcpServerSrc = path.join(libDir, 'mcp.js');
    const mcpServerDest = path.join(mcpDir, 'mcp.js');
    const legacyMcpServerDest = path.join(mcpDir, 'server.mjs');
    const mcpShim = path.join(binDir, 'rawbash-mcp.cmd');
    const scriptsDir = path.join(prefix, 'scripts');
    const installPs1Src = resolveBundledInstallPs1();
    const installPs1Dest = path.join(scriptsDir, 'install.ps1');
    const upgradeShim = path.join(binDir, 'rawbash-upgrade.cmd');

    replaceFileSafe(srcBash, destRawbash);
    replaceLinkSafe(destRawbash, destBash);
    if (srcBwtools) {
        replaceFileSafe(srcBwtools, destBwtools);
    }

    let installedMcpShim = null;
    let installedMcpServer = null;
    const installedMcpFiles = [];
    if (fs.existsSync(mcpServerSrc)) {
        fs.mkdirSync(mcpDir, { recursive: true });
        for (const relFile of MCP_BUNDLE_FILES) {
            const srcFile = path.join(libDir, relFile);
            if (fs.existsSync(srcFile)) {
                const dstFile = path.join(mcpDir, relFile);
                fs.copyFileSync(srcFile, dstFile);
                installedMcpFiles.push(dstFile);
            }
        }
        const mcpPkgJson = path.join(mcpDir, 'package.json');
        fs.writeFileSync(mcpPkgJson, '{"type":"module"}\n', 'utf8');
        installedMcpFiles.push(mcpPkgJson);
        if (fs.existsSync(legacyMcpServerDest)) {
            try { fs.rmSync(legacyMcpServerDest, { force: true }); } catch {}
        }
        fs.writeFileSync(mcpShim, '@echo off\r\nnode "%~dp0..\\mcp\\mcp.js" %*\r\n', 'ascii');
        installedMcpShim = mcpShim;
        installedMcpServer = mcpServerDest;
    }

    let installedUpgradeShim = null;
    let installedUpgradeScript = null;
    if (installPs1Src) {
        fs.mkdirSync(scriptsDir, { recursive: true });
        fs.copyFileSync(installPs1Src, installPs1Dest);
        fs.writeFileSync(
            upgradeShim,
            '@echo off\r\npowershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0..\\scripts\\install.ps1" -Upgrade %*\r\n',
            'ascii'
        );
        installedUpgradeShim = upgradeShim;
        installedUpgradeScript = installPs1Dest;
    }

    let expandedTools = false;
    if (installTools) {
        expandToolsSafely(destBwtools, toolsDir);
        expandedTools = true;
    }

    const pathEntries = [binDir];
    if (expandedTools) pathEntries.push(toolsDir);
    if (updatePath) {
        updateWindowsUserPath({
            addFront: [binDir],
            addBack: expandedTools ? [toolsDir] : [],
        });
    }

    const skillFiles = [];
    if (installSkill) {
        const skillSrc = resolveSkillPath();
        const skillContent = fs.readFileSync(skillSrc, 'utf8');
        const targets = resolveSkillTargets({
            homeDir: options.homeDir,
            extraSkillDirs: options.extraSkillDirs,
        });
        for (const dir of targets) {
            fs.mkdirSync(dir, { recursive: true });
            const dest = path.join(dir, 'SKILL.md');
            fs.writeFileSync(dest, skillContent, 'utf8');
            skillFiles.push(dest);
        }
    }

    const installedVersion = probeRawbashVersion(destRawbash);
    const systemRoot = process.env.SystemRoot || 'C:\\Windows';
    const wslBashShadows = fs.existsSync(path.join(systemRoot, 'System32', 'bash.exe'));
    const manifest = {
        schema: 1,
        version: installedVersion,
        prefix,
        binDir,
        toolsDir: expandedTools ? toolsDir : null,
        mcpShim: installedMcpShim,
        mcpServer: installedMcpServer,
        mcpFiles: installedMcpFiles,
        upgradeShim: installedUpgradeShim,
        upgradeScript: installedUpgradeScript,
        pathEntries: updatePath ? pathEntries : [],
        skillFiles,
        wslBashShadows,
        installedAt: new Date().toISOString(),
    };
    fs.writeFileSync(manifestPath, `${JSON.stringify(manifest, null, 2)}\n`, 'utf8');
    if (installedVersion) {
        writeUpdateCache(prefix, installedVersion, 'install');
    }

    // Post-install self-check
    const checkBash = spawnSync(destRawbash, ['-c', 'echo ok'], { encoding: 'utf8', windowsHide: true });
    if (checkBash.status !== 0 || (checkBash.stdout || '').trim() !== 'ok') {
        throw new Error(`Post-install rawbash.exe self-check failed (exit ${checkBash.status})`);
    }
    if (expandedTools) {
        const testEnv = createShellEnv(process.env, { toolsDir });
        const checkTools = spawnSync(destRawbash, ['-c', 'ls --help >/dev/null && echo tools-ok'], {
            encoding: 'utf8',
            env: testEnv,
            windowsHide: true,
        });
        if (checkTools.status !== 0 || (checkTools.stdout || '').trim() !== 'tools-ok') {
            throw new Error(`Post-install bwtools self-check failed (exit ${checkTools.status})`);
        }
    }

    return manifest;
}

export function uninstall(options = {}) {
    if (process.platform !== 'win32') {
        throw new Error('rawbash uninstall is only supported on Windows.');
    }

    const prefix = path.resolve(options.prefix || defaultPrefix());
    const binDir = path.join(prefix, 'bin');
    const toolsDir = path.join(prefix, 'tools');
    const manifestPath = path.join(prefix, 'install-manifest.json');
    const updatePath = options.updatePath !== false;

    let pathEntries = [binDir, toolsDir];
    let skillFiles = [];
    const ownedFiles = new Set();
    if (fs.existsSync(manifestPath)) {
        try {
            const manifest = JSON.parse(fs.readFileSync(manifestPath, 'utf8'));
            if (Array.isArray(manifest.pathEntries) && manifest.pathEntries.length) {
                pathEntries = manifest.pathEntries;
            }
            if (Array.isArray(manifest.skillFiles)) {
                skillFiles = manifest.skillFiles;
            }
            if (Array.isArray(manifest.mcpFiles)) {
                for (const mf of manifest.mcpFiles) {
                    if (typeof mf === 'string' && mf) ownedFiles.add(mf);
                }
            }
            if (typeof manifest.mcpServer === 'string' && manifest.mcpServer) {
                ownedFiles.add(manifest.mcpServer);
            }
            if (typeof manifest.upgradeScript === 'string' && manifest.upgradeScript) {
                ownedFiles.add(manifest.upgradeScript);
            }
        } catch {
            // Fall back to defaults.
        }
    } else {
        for (const dir of resolveSkillTargets({ homeDir: options.homeDir, extraSkillDirs: options.extraSkillDirs })) {
            const sf = path.join(dir, 'SKILL.md');
            if (fs.existsSync(sf)) skillFiles.push(sf);
        }
    }

    const removedSkills = [];
    for (const sf of skillFiles) {
        if (fs.existsSync(sf)) {
            fs.rmSync(sf, { force: true });
            removedSkills.push(sf);
            const parent = path.dirname(sf);
            if (fs.existsSync(parent) && fs.readdirSync(parent).length === 0) {
                fs.rmdirSync(parent);
            }
        }
    }

    if (updatePath) {
        updateWindowsUserPath({ remove: pathEntries });
    }

    const parentDirsToCheck = new Set();
    for (const ownedFile of ownedFiles) {
        if (ownedFile && fs.existsSync(ownedFile)) {
            fs.rmSync(ownedFile, { force: true });
            parentDirsToCheck.add(path.dirname(ownedFile));
        }
    }
    for (const parentDir of parentDirsToCheck) {
        if (fs.existsSync(parentDir) && fs.readdirSync(parentDir).length === 0) {
            fs.rmdirSync(parentDir);
        }
    }
    const cacheFile = updateCachePath(prefix);
    if (cacheFile && fs.existsSync(cacheFile) && path.dirname(cacheFile).toLowerCase() === prefix.toLowerCase()) {
        fs.rmSync(cacheFile, { force: true });
    }
    cleanupOldFiles(prefix);
    for (const dir of [toolsDir, binDir]) {
        if (fs.existsSync(dir)) {
            fs.rmSync(dir, { recursive: true, force: true });
        }
    }
    if (fs.existsSync(manifestPath)) {
        fs.rmSync(manifestPath, { force: true });
    }
    if (fs.existsSync(prefix) && fs.readdirSync(prefix).length === 0) {
        fs.rmdirSync(prefix);
    }

    return { prefix, removedPathEntries: updatePath ? pathEntries : [], removedSkills };
}

export function doctor(options = {}) {
    const prefix = path.resolve(options.prefix || defaultPrefix());
    const binDir = path.join(prefix, 'bin');
    const toolsDir = path.join(prefix, 'tools');
    const rawbashExe = path.join(binDir, 'rawbash.exe');
    const bashExe = path.join(binDir, 'bash.exe');
    const bwtoolsExe = path.join(binDir, 'bwtools.exe');
    const checks = [];

    const bashExists = fs.existsSync(rawbashExe) && fs.existsSync(bashExe);
    let bashWorks = false;
    if (bashExists && process.platform === 'win32') {
        const res = spawnSync(rawbashExe, ['-c', 'echo ok'], { encoding: 'utf8', windowsHide: true });
        bashWorks = res.status === 0 && (res.stdout || '').trim() === 'ok';
    }
    checks.push({
        name: 'rawbash.exe',
        ok: bashExists && (process.platform !== 'win32' || bashWorks),
        detail: bashExists ? `${rawbashExe} (+ bash.exe)` : `missing at ${rawbashExe}`,
    });

    const missingApplets = BWTOOLS_APPLETS.filter((a) => !fs.existsSync(path.join(toolsDir, `${a}.exe`)));
    checks.push({
        name: `bwtools (${BWTOOLS_APPLETS.length} applets)`,
        ok: fs.existsSync(bwtoolsExe) && missingApplets.length === 0,
        detail: missingApplets.length === 0
            ? `${toolsDir} (${BWTOOLS_APPLETS.length}/${BWTOOLS_APPLETS.length} present)`
            : `missing ${missingApplets.length} applets in ${toolsDir}`,
    });

    if (process.platform === 'win32') {
        const entries = readWindowsUserPath().map((e) => normalizePathEntry(e).toLowerCase());
        const binIdx = entries.indexOf(normalizePathEntry(binDir).toLowerCase());
        const toolsIdx = entries.indexOf(normalizePathEntry(toolsDir).toLowerCase());
        const pathOk = binIdx >= 0 && (toolsIdx < 0 || binIdx < toolsIdx);
        checks.push({
            name: 'User PATH',
            ok: pathOk,
            detail: `bin=${binIdx >= 0 ? `#${binIdx + 1}` : 'missing'}, tools=${toolsIdx >= 0 ? `#${toolsIdx + 1}` : 'missing'}`,
        });
    }

    const targets = resolveSkillTargets({ homeDir: options.homeDir, extraSkillDirs: options.extraSkillDirs });
    const installedSkills = targets.map((d) => path.join(d, 'SKILL.md')).filter((f) => fs.existsSync(f));
    checks.push({
        name: 'Global Agent Skill',
        ok: installedSkills.length > 0,
        detail: installedSkills.length > 0 ? installedSkills.join(', ') : `not installed (expected ${path.join(targets[0], 'SKILL.md')})`,
    });

    return { ok: checks.every((c) => c.ok), prefix, version: getInstalledVersion({ prefix }), checks };
}

export async function upgrade(options = {}) {
    const prefix = path.resolve(options.prefix || defaultPrefix());
    const repo = options.repo || DEFAULT_REPO;
    const current = getInstalledVersion({ prefix });
    const manifestPath = path.join(prefix, 'install-manifest.json');
    let prevManifest = null;
    if (fs.existsSync(manifestPath)) {
        try {
            prevManifest = JSON.parse(fs.readFileSync(manifestPath, 'utf8'));
        } catch {}
    }

    if (options.checkOnly) {
        const res = await checkForUpdate({
            prefix,
            currentVersion: current,
            repo,
            timeoutMs: options.timeoutMs || 4000,
            writeCache: true,
        });
        return { checkedOnly: true, prefix, ...res };
    }

    if (process.platform !== 'win32') {
        throw new Error('rawbash upgrade is only supported on Windows.');
    }

    const installOpts = {
        prefix,
        installTools: options.installTools !== undefined ? options.installTools : (prevManifest ? prevManifest.toolsDir !== null : true),
        updatePath: options.updatePath !== undefined ? options.updatePath : (prevManifest ? (prevManifest.pathEntries || []).length > 0 : true),
        installSkill: options.installSkill !== undefined ? options.installSkill : (prevManifest ? (prevManifest.skillFiles || []).length > 0 : true),
        homeDir: options.homeDir,
        extraSkillDirs: options.extraSkillDirs,
    };

    if (options.fromDir) {
        const manifest = install({ ...installOpts, fromDir: options.fromDir });
        return {
            upgraded: true,
            upToDate: false,
            previousVersion: current,
            version: manifest.version,
            source: path.resolve(options.fromDir),
            manifest,
        };
    }

    const targetSpec = options.version || 'latest';
    let bundled = null;
    let bundledVer = null;
    try {
        bundled = resolveBinaries();
        bundledVer = probeRawbashVersion(bundled.bashPath);
    } catch {
        bundled = null;
    }

    let release = null;
    let releaseErr = null;
    try {
        release = await fetchRelease({ repo, version: targetSpec, timeoutMs: options.timeoutMs || 10000 });
        writeUpdateCache(prefix, release.version, 'github');
    } catch (err) {
        releaseErr = err;
    }

    // If GitHub API is unreachable/timed out, gracefully upgrade from bundled @rawbash/win32-x64 when available.
    if (!release) {
        if (targetSpec === 'latest' && bundled && bundledVer) {
            if (!options.force && current && compareSemver(bundledVer, current) <= 0) {
                return {
                    upgraded: false,
                    upToDate: true,
                    previousVersion: current,
                    version: current,
                    latest: bundledVer,
                    url: null,
                };
            }
            const manifest = install({ ...installOpts, fromDir: path.dirname(bundled.bashPath) });
            return {
                upgraded: true,
                upToDate: false,
                previousVersion: current,
                version: manifest.version,
                source: bundled.source,
                manifest,
            };
        }
        throw releaseErr;
    }

    if (!options.force && current && compareSemver(release.version, current) <= 0) {
        return {
            upgraded: false,
            upToDate: true,
            previousVersion: current,
            version: current,
            latest: release.version,
            url: release.htmlUrl,
        };
    }

    // Reuse bundled @rawbash/win32-x64 binaries when they already match target version.
    if (bundled && bundledVer && compareSemver(bundledVer, release.version) >= 0 && targetSpec === 'latest') {
        const manifest = install({ ...installOpts, fromDir: path.dirname(bundled.bashPath) });
        return {
            upgraded: true,
            upToDate: false,
            previousVersion: current,
            version: manifest.version,
            source: bundled.source,
            manifest,
        };
    }

    const tempStage = fs.mkdtempSync(path.join(os.tmpdir(), 'rawbash-upgrade-'));
    try {
        const { zipPath, sha256 } = await downloadAndVerifyReleaseZip(release, tempStage);
        const extractDir = path.join(tempStage, 'extracted');
        runPowerShell(
            'Expand-Archive -LiteralPath $env:RB_ZIP -DestinationPath $env:RB_OUT -Force',
            { RB_ZIP: zipPath, RB_OUT: extractDir }
        );
        const manifest = install({ ...installOpts, fromDir: extractDir });
        return {
            upgraded: true,
            upToDate: false,
            previousVersion: current,
            version: manifest.version,
            sha256,
            source: release.htmlUrl,
            manifest,
        };
    } finally {
        try { fs.rmSync(tempStage, { recursive: true, force: true }); } catch {}
    }
}
