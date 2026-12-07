import fs from 'node:fs';
import path from 'node:path';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';

const pkgRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const require = createRequire(import.meta.url);

export const PLATFORM_PACKAGES = {
    'win32-x64': '@bash-win/win32-x64',
};

export function resolveBinaries(options = {}) {
    const fromDir = options.fromDir || process.env.BASH_WIN_BIN_DIR || '';
    if (fromDir) {
        const resolved = path.resolve(fromDir);
        const bashPath = path.join(resolved, 'bash.exe');
        const bwtoolsPath = path.join(resolved, 'bwtools.exe');
        if (!fs.existsSync(bashPath)) {
            throw new Error(`bash.exe not found in '${resolved}'`);
        }
        return {
            source: resolved,
            bashPath,
            bwtoolsPath: fs.existsSync(bwtoolsPath) ? bwtoolsPath : null,
        };
    }

    const key = `${process.platform}-${process.arch}`;
    const pkgName = PLATFORM_PACKAGES[key];
    if (pkgName) {
        try {
            const pkgJson = require.resolve(`${pkgName}/package.json`);
            const binDir = path.join(path.dirname(pkgJson), 'bin');
            const bashPath = path.join(binDir, 'bash.exe');
            const bwtoolsPath = path.join(binDir, 'bwtools.exe');
            if (fs.existsSync(bashPath)) {
                return {
                    source: pkgName,
                    bashPath,
                    bwtoolsPath: fs.existsSync(bwtoolsPath) ? bwtoolsPath : null,
                };
            }
        } catch {
            // Fall through to local repo checkout fallback.
        }
    }

    // Fallback when running directly from a source checkout
    const repoOut = path.resolve(pkgRoot, '..', '..', 'out');
    const localBash = path.join(repoOut, 'bash.exe');
    const localBwtools = path.join(repoOut, 'bwtools.exe');
    if (fs.existsSync(localBash)) {
        return {
            source: repoOut,
            bashPath: localBash,
            bwtoolsPath: fs.existsSync(localBwtools) ? localBwtools : null,
        };
    }

    if (process.platform !== 'win32') {
        throw new Error(`bash-win prebuilt binaries are for Windows (current platform: ${key}).`);
    }
    throw new Error(
        `Unable to locate prebuilt bash.exe for ${key}. ` +
        `Reinstall with optional dependencies enabled or pass --from <dir>.`
    );
}

export function resolveSkillPath() {
    const candidates = [
        path.join(pkgRoot, 'skills', 'bash-win', 'SKILL.md'),
        path.resolve(pkgRoot, '..', '..', 'skills', 'bash-win', 'SKILL.md'),
    ];
    for (const candidate of candidates) {
        if (fs.existsSync(candidate)) {
            return candidate;
        }
    }
    throw new Error('Bundled skills/bash-win/SKILL.md not found.');
}
