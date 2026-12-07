#!/usr/bin/env node
import { createShellEnv, resolveBinaries, startMcpServer } from '../index.js';

let bashPath = null;
let env = null;
try {
    const resolved = resolveBinaries();
    bashPath = resolved.bashPath;
    env = createShellEnv();
} catch {
    // Fall back to installed %LOCALAPPDATA%\rawbash or PATH auto-detection.
}

startMcpServer({ bashPath, env });
