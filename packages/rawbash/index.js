import { resolveBinaries, resolveSkillPath } from './lib/platform.js';
import { startMcpServer } from './lib/mcp.js';
import {
    BWTOOLS_APPLETS,
    createShellEnv,
    defaultPrefix,
    doctor,
    ensureToolsDir,
    install,
    resolveSkillTargets,
    uninstall,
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
export const skillPath = resolveSkillPath();

export {
    BWTOOLS_APPLETS,
    createShellEnv,
    defaultPrefix,
    doctor,
    ensureToolsDir,
    install,
    resolveBinaries,
    resolveSkillPath,
    resolveSkillTargets,
    startMcpServer,
    uninstall,
};
