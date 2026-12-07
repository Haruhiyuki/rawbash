import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { spawnSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';
import { resolveBinaries, resolveSkillPath } from './platform.js';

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

export function ensureToolsDir(targetDir, options = {}) {
    const { bwtoolsPath } = resolveBinaries(options);
    if (!bwtoolsPath) {
        throw new Error('bwtools.exe is not available.');
    }
    const dir = path.resolve(targetDir || path.join(defaultPrefix(), 'tools'));
    const allPresent = BWTOOLS_APPLETS.every((a) => fs.existsSync(path.join(dir, `${a}.exe`)));
    if (!options.force && allPresent) {
        return dir;
    }
    if (fs.existsSync(dir)) {
        fs.rmSync(dir, { recursive: true, force: true });
    }
    const res = spawnSync(bwtoolsPath, ['--install', dir], {
        encoding: 'utf8',
        windowsHide: true,
    });
    if (res.error) throw res.error;
    if (res.status !== 0) {
        throw new Error(`bwtools.exe --install failed (exit ${res.status}): ${(res.stderr || '').trim()}`);
    }
    return dir;
}

export function createShellEnv(baseEnv = process.env, options = {}) {
    const env = { ...baseEnv };
    const includeTools = options.includeTools !== false;
    if (!includeTools) return env;

    const toolsDir = options.toolsDir || ensureToolsDir(undefined, options);
    const pathKey = Object.keys(env).find((k) => k.toLowerCase() === 'path') || 'PATH';
    const current = env[pathKey] || '';
    const entries = current ? current.split(';').filter(Boolean) : [];
    const normTools = normalizePathEntry(toolsDir).toLowerCase();
    const exists = entries.some((e) => normalizePathEntry(e).toLowerCase() === normTools);
    env[pathKey] = exists ? current : (entries.length ? `${entries.join(';')};${toolsDir}` : toolsDir);
    return env;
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
    const destRawbash = path.join(binDir, 'rawbash.exe');
    const destBash = path.join(binDir, 'bash.exe');
    const destBwtools = path.join(binDir, 'bwtools.exe');
    const mcpDir = path.join(prefix, 'mcp');
    const mcpServerSrc = path.join(path.dirname(fileURLToPath(import.meta.url)), 'mcp.js');
    const mcpServerDest = path.join(mcpDir, 'server.mjs');
    const mcpShim = path.join(binDir, 'rawbash-mcp.cmd');
    fs.copyFileSync(srcBash, destRawbash);
    if (fs.existsSync(destBash)) fs.rmSync(destBash, { force: true });
    try {
        fs.linkSync(destRawbash, destBash);
    } catch {
        fs.copyFileSync(destRawbash, destBash);
    }
    if (srcBwtools) {
        fs.copyFileSync(srcBwtools, destBwtools);
    }
    let installedMcpShim = null;
    let installedMcpServer = null;
    if (fs.existsSync(mcpServerSrc)) {
        fs.mkdirSync(mcpDir, { recursive: true });
        fs.copyFileSync(mcpServerSrc, mcpServerDest);
        fs.writeFileSync(mcpShim, '@echo off\r\nnode "%~dp0..\\mcp\\server.mjs" %*\r\n', 'ascii');
        installedMcpShim = mcpShim;
        installedMcpServer = mcpServerDest;
    }

    let expandedTools = false;
    if (installTools) {
        if (fs.existsSync(toolsDir)) {
            fs.rmSync(toolsDir, { recursive: true, force: true });
        }
        const res = spawnSync(destBwtools, ['--install', toolsDir], {
            encoding: 'utf8',
            windowsHide: true,
        });
        if (res.error) throw res.error;
        if (res.status !== 0) {
            throw new Error(`bwtools.exe --install failed (exit ${res.status}): ${(res.stderr || '').trim()}`);
        }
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

    const systemRoot = process.env.SystemRoot || 'C:\\Windows';
    const wslBashShadows = fs.existsSync(path.join(systemRoot, 'System32', 'bash.exe'));
    const manifest = {
        schema: 1,
        prefix,
        binDir,
        toolsDir: expandedTools ? toolsDir : null,
        mcpShim: installedMcpShim,
        mcpServer: installedMcpServer,
        pathEntries: updatePath ? pathEntries : [],
        skillFiles,
        wslBashShadows,
        installedAt: new Date().toISOString(),
    };
    fs.writeFileSync(manifestPath, `${JSON.stringify(manifest, null, 2)}\n`, 'utf8');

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
    let mcpServer = null;
    if (fs.existsSync(manifestPath)) {
        try {
            const manifest = JSON.parse(fs.readFileSync(manifestPath, 'utf8'));
            if (Array.isArray(manifest.pathEntries) && manifest.pathEntries.length) {
                pathEntries = manifest.pathEntries;
            }
            if (Array.isArray(manifest.skillFiles)) {
                skillFiles = manifest.skillFiles;
            }
            if (typeof manifest.mcpServer === 'string' && manifest.mcpServer) {
                mcpServer = manifest.mcpServer;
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

    if (mcpServer && fs.existsSync(mcpServer)) {
        fs.rmSync(mcpServer, { force: true });
        const mcpDir = path.dirname(mcpServer);
        if (fs.existsSync(mcpDir) && fs.readdirSync(mcpDir).length === 0) {
            fs.rmdirSync(mcpDir);
        }
    }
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

    return { ok: checks.every((c) => c.ok), prefix, checks };
}
