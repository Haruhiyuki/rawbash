import {
    hasAsarArchiveSegment,
    resolveBinaries,
    resolveSkillPath,
    resolveUnpackedPath,
    tryResolveSkillPath,
} from './lib/platform.js';
import {
    DEFAULT_ALLOWLIST_POSIX,
    DEFAULT_ALLOWLIST_WIN32,
    DEFAULT_TOOLS_PRECEDENCE,
    filterEnv,
    reorderPathForTools,
} from './lib/env.js';
import { exec } from './lib/exec.js';
import { startMcpServer } from './lib/mcp.js';
import { checkForUpdate, compareSemver } from './lib/update.js';
import {
    BWTOOLS_APPLETS,
    createShellEnv,
    defaultPrefix,
    doctor,
    ensureToolsDir,
    ensureToolsDirAsync,
    getInstalledVersion,
    install,
    resolveSkillTargets,
    sdkToolsCacheDir,
    uninstall,
    upgrade,
} from './lib/installer.js';

let cached = null;
function tryResolve() {
    if (!cached) {
        try {
            cached = resolveBinaries();
        } catch {
            cached = { bashPath: null, bwtoolsPath: null, source: null };
        }
    }
    return cached;
}

export const bashPath = tryResolve().bashPath;
export const bwtoolsPath = tryResolve().bwtoolsPath;
export const skillPath = tryResolveSkillPath();

export {
    BWTOOLS_APPLETS,
    DEFAULT_ALLOWLIST_POSIX,
    DEFAULT_ALLOWLIST_WIN32,
    DEFAULT_TOOLS_PRECEDENCE,
    checkForUpdate,
    compareSemver,
    createShellEnv,
    defaultPrefix,
    doctor,
    ensureToolsDir,
    ensureToolsDirAsync,
    exec,
    filterEnv,
    getInstalledVersion,
    hasAsarArchiveSegment,
    install,
    reorderPathForTools,
    resolveBinaries,
    resolveSkillPath,
    resolveSkillTargets,
    resolveUnpackedPath,
    sdkToolsCacheDir,
    startMcpServer,
    tryResolveSkillPath,
    uninstall,
    upgrade,
};
