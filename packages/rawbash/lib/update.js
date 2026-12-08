import crypto from 'node:crypto';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';

export const DEFAULT_REPO = 'Haruhiyuki/rawbash';

export function parseSemver(raw) {
    if (typeof raw !== 'string') return null;
    const m = raw.trim().match(/^v?(\d+)\.(\d+)\.(\d+)/i);
    if (!m) return null;
    return [Number(m[1]), Number(m[2]), Number(m[3])];
}

export function normalizeVersion(raw) {
    const p = parseSemver(raw);
    return p ? `${p[0]}.${p[1]}.${p[2]}` : null;
}

export function compareSemver(a, b) {
    const pa = parseSemver(a);
    const pb = parseSemver(b);
    if (!pa || !pb) return 0;
    for (let i = 0; i < 3; i += 1) {
        if (pa[i] !== pb[i]) return pa[i] > pb[i] ? 1 : -1;
    }
    return 0;
}

export function updateCachePath(prefix) {
    if (process.env.RAWBASH_UPDATE_FILE) {
        return path.resolve(process.env.RAWBASH_UPDATE_FILE);
    }
    if (process.platform === 'win32') {
        const root = prefix || path.join(process.env.LOCALAPPDATA || path.join(os.homedir(), 'AppData', 'Local'), 'rawbash');
        return path.join(root, 'update-check.json');
    }
    return path.join(os.homedir(), '.rawbash-update');
}

export function readUpdateCache(prefix) {
    try {
        const file = updateCachePath(prefix);
        if (!fs.existsSync(file)) return null;
        return JSON.parse(fs.readFileSync(file, 'utf8'));
    } catch {
        return null;
    }
}

export function writeUpdateCache(prefix, latest, source = 'github') {
    const norm = normalizeVersion(latest);
    if (!norm) return null;
    try {
        const file = updateCachePath(prefix);
        fs.mkdirSync(path.dirname(file), { recursive: true });
        const payload = {
            latest: norm,
            checkedAt: Math.floor(Date.now() / 1000),
            source,
        };
        fs.writeFileSync(file, `${JSON.stringify(payload)}\n`, 'utf8');
        return file;
    } catch {
        return null;
    }
}

export async function fetchRelease({ repo = DEFAULT_REPO, version = 'latest', timeoutMs = 4000 } = {}) {
    const tag = version === 'latest' ? 'latest' : (version.startsWith('v') ? version : `v${version}`);
    const url = tag === 'latest'
        ? `https://api.github.com/repos/${repo}/releases/latest`
        : `https://api.github.com/repos/${repo}/releases/tags/${encodeURIComponent(tag)}`;
    const res = await fetch(url, {
        headers: {
            'User-Agent': 'rawbash-cli',
            Accept: 'application/vnd.github+json',
        },
        signal: AbortSignal.timeout(timeoutMs),
    });
    if (!res.ok) {
        throw new Error(`GitHub API ${res.status} fetching ${url}`);
    }
    const data = await res.json();
    const latest = normalizeVersion(data.tag_name || data.name || '');
    if (!latest) {
        throw new Error(`Could not parse release version from '${data.tag_name || ''}'`);
    }
    return {
        tag: data.tag_name || `v${latest}`,
        version: latest,
        htmlUrl: data.html_url || `https://github.com/${repo}/releases/tag/v${latest}`,
        assets: Array.isArray(data.assets) ? data.assets : [],
    };
}

export async function checkForUpdate({
    prefix,
    currentVersion,
    repo = DEFAULT_REPO,
    timeoutMs = 2500,
    writeCache = true,
} = {}) {
    const current = normalizeVersion(currentVersion);
    try {
        const rel = await fetchRelease({ repo, version: 'latest', timeoutMs });
        if (writeCache) {
            writeUpdateCache(prefix, rel.version, 'github');
        }
        const updateAvailable = current ? compareSemver(rel.version, current) > 0 : false;
        return {
            ok: true,
            current,
            latest: rel.version,
            updateAvailable,
            url: rel.htmlUrl,
            error: null,
        };
    } catch (err) {
        return {
            ok: false,
            current,
            latest: null,
            updateAvailable: false,
            url: null,
            error: err.message || String(err),
        };
    }
}

export async function downloadAndVerifyReleaseZip(release, destDir, { timeoutMs = 60000 } = {}) {
    const zipAsset = release.assets.find((a) => /win32-x64\.zip$/i.test(a.name || ''));
    if (!zipAsset || !zipAsset.browser_download_url) {
        throw new Error(`No win32-x64.zip asset found in release ${release.tag}.`);
    }
    fs.mkdirSync(destDir, { recursive: true });
    const zipPath = path.join(destDir, path.basename(zipAsset.name));

    const zipRes = await fetch(zipAsset.browser_download_url, {
        headers: { 'User-Agent': 'rawbash-cli' },
        signal: AbortSignal.timeout(timeoutMs),
    });
    if (!zipRes.ok) {
        throw new Error(`Download failed (${zipRes.status}) for ${zipAsset.name}`);
    }
    const zipBuf = Buffer.from(await zipRes.arrayBuffer());
    fs.writeFileSync(zipPath, zipBuf);

    const sumAsset = release.assets.find((a) => a.name === 'SHA256SUMS.txt');
    let sha256 = crypto.createHash('sha256').update(zipBuf).digest('hex').toLowerCase();
    if (sumAsset && sumAsset.browser_download_url) {
        const sumRes = await fetch(sumAsset.browser_download_url, {
            headers: { 'User-Agent': 'rawbash-cli' },
            signal: AbortSignal.timeout(10000),
        });
        if (!sumRes.ok) {
            throw new Error(`Failed to fetch SHA256SUMS.txt (${sumRes.status})`);
        }
        const lines = (await sumRes.text()).split(/\r?\n/);
        const match = lines.find((l) => l.trim().endsWith(zipAsset.name));
        if (match) {
            const expected = match.trim().split(/\s+/)[0].toLowerCase();
            if (expected !== sha256) {
                throw new Error(`SHA-256 mismatch for ${zipAsset.name}: expected ${expected}, got ${sha256}`);
            }
        }
    }
    return { zipPath, sha256, assetName: zipAsset.name };
}
