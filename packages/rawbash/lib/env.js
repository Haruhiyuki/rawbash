export const DEFAULT_TOOLS_PRECEDENCE = 'before-system32';

const VALID_TOOLS_PRECEDENCE = new Set(['append', 'before-system32', 'prepend']);
const VALID_ENV_POLICY = new Set(['inherit', 'allowlist']);

export const DEFAULT_ALLOWLIST_WIN32 = Object.freeze([
    'PATH',
    'PATHEXT',
    'SYSTEMROOT',
    'WINDIR',
    'COMSPEC',
    'SYSTEMDRIVE',
    'TEMP',
    'TMP',
    'USERPROFILE',
    'HOMEDRIVE',
    'HOMEPATH',
    'HOME',
    'LOCALAPPDATA',
    'APPDATA',
    'PROGRAMDATA',
    'PROGRAMFILES',
    'PROGRAMFILES(X86)',
    'COMMONPROGRAMFILES',
    'COMMONPROGRAMFILES(X86)',
    'OS',
    'PROCESSOR_ARCHITECTURE',
    'NUMBER_OF_PROCESSORS',
    'COMPUTERNAME',
    'USERNAME',
    'USERDOMAIN',
    'LANG',
    'LC_ALL',
    'LC_CTYPE',
    'TERM',
    'COLORTERM',
    'NO_COLOR',
    'TZ',
    'RAWBASH_NO_UPDATE_CHECK',
]);

export const DEFAULT_ALLOWLIST_POSIX = Object.freeze([
    'PATH',
    'HOME',
    'USER',
    'LOGNAME',
    'SHELL',
    'TMPDIR',
    'TMP',
    'TEMP',
    'LANG',
    'LC_ALL',
    'LC_CTYPE',
    'TERM',
    'COLORTERM',
    'NO_COLOR',
    'TZ',
    'PWD',
    'SHLVL',
    'RAWBASH_NO_UPDATE_CHECK',
]);

const DEFAULT_ALLOWLIST_WIN32_LOWER = new Set(DEFAULT_ALLOWLIST_WIN32.map((k) => k.toLowerCase()));
const DEFAULT_ALLOWLIST_POSIX_SET = new Set(DEFAULT_ALLOWLIST_POSIX);

export function findPathKey(env, platform = process.platform) {
    if (!env) return 'PATH';
    if (platform === 'win32') {
        const found = Object.keys(env).find((k) => k.toLowerCase() === 'path');
        return found || 'PATH';
    }
    return Object.prototype.hasOwnProperty.call(env, 'PATH') ? 'PATH' : 'PATH';
}

function lookupEnv(env, name, platform = process.platform) {
    if (!env) return undefined;
    if (platform === 'win32') {
        const target = name.toLowerCase();
        for (const [k, v] of Object.entries(env)) {
            if (k.toLowerCase() === target) return v;
        }
        return undefined;
    }
    return env[name];
}

function stripOuterQuotes(s) {
    if (s.length >= 2 && s.startsWith('"') && s.endsWith('"')) {
        return s.slice(1, -1);
    }
    return s;
}

function normalizePathForCompare(entry, platform = process.platform, env = process.env) {
    if (!entry) return '';
    let s = String(entry);
    if (!s) return '';
    if (platform === 'win32') {
        s = stripOuterQuotes(s);
        if (!s) return '';
        const sysRoot = lookupEnv(env, 'SystemRoot', 'win32') || lookupEnv(env, 'WINDIR', 'win32') || 'C:\\Windows';
        s = s.replace(/%(?:SystemRoot|WINDIR)%/gi, sysRoot);
        s = s.replace(/\//g, '\\');
        while (s.length > 3 && s.endsWith('\\')) {
            s = s.slice(0, -1);
        }
        return s.toLowerCase();
    }
    while (s.length > 1 && s.endsWith('/')) {
        s = s.slice(0, -1);
    }
    return s;
}

function isSystem32Entry(entry, platform = process.platform, env = process.env) {
    if (platform !== 'win32') return false;
    const norm = normalizePathForCompare(entry, 'win32', env);
    if (!norm) return false;
    const sysRoot = lookupEnv(env, 'SystemRoot', 'win32') || lookupEnv(env, 'WINDIR', 'win32') || 'C:\\Windows';
    const normSysRoot = normalizePathForCompare(sysRoot, 'win32', env);
    const normSys32 = normSysRoot.endsWith('\\') ? `${normSysRoot}system32` : `${normSysRoot}\\system32`;
    return norm === normSys32;
}

export function reorderPathForTools(pathVal, toolsDir, precedence = DEFAULT_TOOLS_PRECEDENCE, options = {}) {
    if (!VALID_TOOLS_PRECEDENCE.has(precedence)) {
        throw new RangeError(
            `Invalid toolsPrecedence '${precedence}'. Expected 'append', 'before-system32', or 'prepend'.`
        );
    }
    // An absent or empty PATH intentionally isolates command lookup.
    if (pathVal == null || pathVal === '' || !toolsDir) return pathVal;
    const raw = String(pathVal);
    const platform = options.platform || process.platform;
    const env = options.env || process.env;
    const sep = platform === 'win32' ? ';' : ':';
    const cleanToolsDir = String(toolsDir);
    const normTools = normalizePathForCompare(cleanToolsDir, platform, env);

    if (!normTools || cleanToolsDir.includes(sep) ||
        (precedence === 'before-system32' && isSystem32Entry(cleanToolsDir, platform, env))) {
        return pathVal;
    }

    const entries = raw.split(sep);

    if (precedence === 'append') {
        const exists = entries.some((e) => normalizePathForCompare(e, platform, env) === normTools);
        return exists ? raw : `${raw}${sep}${cleanToolsDir}`;
    }

    // Deduplicate existing occurrences of toolsDir while preserving empty entries and relative order.
    const filtered = entries.filter((e) => normalizePathForCompare(e, platform, env) !== normTools);

    if (precedence === 'prepend') {
        return [cleanToolsDir, ...filtered].join(sep);
    }

    // 'before-system32': insert immediately before the first System32 entry on Windows, else append.
    const sys32Idx = filtered.findIndex((e) => isSystem32Entry(e, platform, env));
    if (sys32Idx >= 0) {
        filtered.splice(sys32Idx, 0, cleanToolsDir);
        return filtered.join(sep);
    }
    filtered.push(cleanToolsDir);
    return filtered.join(sep);
}

export function normalizeEnvObject(env, platform = process.platform) {
    const out = {};
    if (!env) return out;
    if (platform !== 'win32') {
        for (const [k, v] of Object.entries(env)) {
            if (v !== undefined && v !== null) out[k] = String(v);
        }
        return out;
    }
    const keyMap = new Map();
    for (const [k, v] of Object.entries(env)) {
        const lower = k.toLowerCase();
        if (v === undefined || v === null) {
            const prev = keyMap.get(lower);
            if (prev) {
                delete out[prev];
                keyMap.delete(lower);
            }
            continue;
        }
        const prev = keyMap.get(lower);
        if (prev && prev !== k) {
            delete out[prev];
        }
        keyMap.set(lower, k);
        out[k] = String(v);
    }
    return out;
}

export function setEnvValue(env, key, value, platform = process.platform) {
    if (platform === 'win32') {
        const lower = key.toLowerCase();
        const existing = Object.keys(env).find((k) => k.toLowerCase() === lower);
        if (value === undefined || value === null) {
            if (existing) delete env[existing];
            return;
        }
        if (existing) {
            env[existing] = String(value);
        } else {
            env[key] = String(value);
        }
        return;
    }
    if (value === undefined || value === null) {
        delete env[key];
    } else {
        env[key] = String(value);
    }
}

export function filterEnv(baseEnv = process.env, options = {}) {
    const envPolicy = options.envPolicy || 'inherit';
    if (!VALID_ENV_POLICY.has(envPolicy)) {
        throw new RangeError(`Invalid envPolicy '${envPolicy}'. Expected 'inherit' or 'allowlist'.`);
    }
    const platform = options.platform || process.platform;
    const normalizedBase = normalizeEnvObject(baseEnv, platform);

    let result;
    if (envPolicy === 'inherit') {
        result = { ...normalizedBase };
    } else {
        result = {};
        const extraAllowed = Array.isArray(options.allowEnv) ? options.allowEnv : [];
        if (platform === 'win32') {
            const allowedLower = new Set(DEFAULT_ALLOWLIST_WIN32_LOWER);
            for (const name of extraAllowed) {
                if (typeof name === 'string' && name.trim()) {
                    allowedLower.add(name.trim().toLowerCase());
                }
            }
            for (const [k, v] of Object.entries(normalizedBase)) {
                if (allowedLower.has(k.toLowerCase())) {
                    result[k] = v;
                }
            }
        } else {
            const allowed = new Set(DEFAULT_ALLOWLIST_POSIX_SET);
            for (const name of extraAllowed) {
                if (typeof name === 'string' && name.trim()) {
                    allowed.add(name.trim());
                }
            }
            for (const [k, v] of Object.entries(normalizedBase)) {
                if (allowed.has(k)) {
                    result[k] = v;
                }
            }
        }
    }

    if (options.extraEnv && typeof options.extraEnv === 'object') {
        for (const [k, v] of Object.entries(options.extraEnv)) {
            setEnvValue(result, k, v, platform);
        }
    }

    return result;
}

// These controls are case-insensitive even when preparing a Windows environment on POSIX.
export function readToolsControls(env) {
    const controls = {};
    for (const [key, value] of Object.entries(env || {})) {
        const name = key.toUpperCase();
        if (name === 'RAWBASH_TOOLS_PRECEDENCE' || name === 'RAWBASH_TOOLS_DIR') {
            controls[name] = value;
        }
    }
    return controls;
}

export function applyNativeToolsPolicy(childEnv, explicitEnv) {
    // Read the original overrides before null/undefined disappear during filtering.
    const controls = readToolsControls(explicitEnv);
    const mode = String(controls.RAWBASH_TOOLS_PRECEDENCE ?? '').trim().toLowerCase() || 'off';
    if (!['off', 'before-system32', 'prepend'].includes(mode)) {
        throw new RangeError(`Invalid RAWBASH_TOOLS_PRECEDENCE '${mode}'. Expected off, before-system32 or prepend.`);
    }
    for (const key of Object.keys(childEnv)) {
        if (/^RAWBASH_TOOLS_(PRECEDENCE|DIR)$/i.test(key)) delete childEnv[key];
    }
    childEnv.RAWBASH_TOOLS_PRECEDENCE = mode;
    const dir = String(controls.RAWBASH_TOOLS_DIR ?? '');
    if (dir.trim()) childEnv.RAWBASH_TOOLS_DIR = dir;
}
