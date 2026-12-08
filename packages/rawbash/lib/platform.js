import fs from 'node:fs';
import path from 'node:path';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';

const pkgRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const require = createRequire(import.meta.url);

export const PLATFORM_PACKAGES = {
    'win32-x64': '@rawbash/win32-x64',
};

const ASAR_SEGMENT_RE = /(^|[\\/])([^\\/]+\.asar)(?=[\\/]|$)/g;

export function hasAsarArchiveSegment(filePath) {
    if (!filePath) return false;
    ASAR_SEGMENT_RE.lastIndex = 0;
    return ASAR_SEGMENT_RE.test(String(filePath));
}

export function resolveUnpackedPath(filePath) {
    if (!filePath) return filePath;
    const raw = String(filePath);
    if (!hasAsarArchiveSegment(raw)) return raw;
    ASAR_SEGMENT_RE.lastIndex = 0;
    return raw.replace(ASAR_SEGMENT_RE, '$1$2.unpacked');
}

function resolveDirBinaries(dirPath, sourceLabel) {
    const resolved = path.resolve(dirPath);
    const isAsar = hasAsarArchiveSegment(resolved);
    const effectiveDir = isAsar ? resolveUnpackedPath(resolved) : resolved;
    const bashPath = path.join(effectiveDir, 'bash.exe');
    const bwtoolsPath = path.join(effectiveDir, 'bwtools.exe');

    if (fs.existsSync(bashPath)) {
        return {
            source: sourceLabel || effectiveDir,
            bashPath,
            bwtoolsPath: fs.existsSync(bwtoolsPath) ? bwtoolsPath : null,
        };
    }

    if (isAsar) {
        throw new Error(
            `Found rawbash inside an Electron ASAR archive ('${resolved}'), ` +
            `but the unpacked binary is missing at '${bashPath}'. ` +
            `Configure asarUnpack (e.g. "**/node_modules/@rawbash/win32-x64/**") so native executables are unpacked.`
        );
    }

    return null;
}

export function resolveBinaries(options = {}) {
    const fromDir = options.fromDir || process.env.RAWBASH_BIN_DIR || '';
    if (fromDir) {
        const found = resolveDirBinaries(fromDir, null);
        if (!found) {
            throw new Error(`bash.exe not found in '${path.resolve(fromDir)}'`);
        }
        return found;
    }

    const key = `${process.platform}-${process.arch}`;
    const pkgName = PLATFORM_PACKAGES[key];
    if (pkgName) {
        let pkgJson = null;
        try {
            pkgJson = require.resolve(`${pkgName}/package.json`);
        } catch {
            // Optional platform package not installed; fall through to local repo checkout.
        }
        if (pkgJson) {
            const binDir = path.join(path.dirname(pkgJson), 'bin');
            const found = resolveDirBinaries(binDir, pkgName);
            if (found) return found;
        }
    }

    // Fallback when running directly from a source checkout
    const repoOut = path.resolve(pkgRoot, '..', '..', 'out');
    const localFound = resolveDirBinaries(repoOut, repoOut);
    if (localFound) {
        return localFound;
    }

    if (process.platform !== 'win32') {
        throw new Error(`rawbash prebuilt binaries are for Windows (current platform: ${key}).`);
    }
    throw new Error(
        `Unable to locate prebuilt bash.exe for ${key}. ` +
        `Reinstall with optional dependencies enabled or pass --from <dir>.`
    );
}

export function tryResolveSkillPath() {
    const candidates = [
        path.join(pkgRoot, 'skills', 'rawbash', 'SKILL.md'),
        path.resolve(pkgRoot, '..', '..', 'skills', 'rawbash', 'SKILL.md'),
    ];
    for (const candidate of candidates) {
        const unpacked = resolveUnpackedPath(candidate);
        if (unpacked !== candidate && fs.existsSync(unpacked)) {
            return unpacked;
        }
        if (fs.existsSync(candidate)) {
            return candidate;
        }
    }
    return null;
}

export function resolveSkillPath() {
    const found = tryResolveSkillPath();
    if (found) return found;
    throw new Error('Bundled skills/rawbash/SKILL.md not found.');
}
