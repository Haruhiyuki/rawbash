#!/usr/bin/env node
import path from 'node:path';
import {
    BWTOOLS_APPLETS,
    checkForUpdate,
    defaultPrefix,
    doctor,
    ensureToolsDir,
    install,
    resolveBinaries,
    resolveSkillPath,
    startMcpServer,
    uninstall,
    upgrade,
} from '../index.js';

function usage() {
    console.log(`Usage: npx @rawbash/cli <command> [options]

Commands:
  install       Install native rawbash.exe (+ bash.exe), expand ${BWTOOLS_APPLETS.length} bwtools
                utilities, configure User PATH, install rawbash-mcp & rawbash-upgrade,
                and write global Agent Skill
  upgrade       Upgrade an existing installation in place (supports running shells)
  uninstall     Remove installed binaries, User PATH entries, and global Skills
  doctor        Check installed binaries, bwtools applets, PATH, Skills, and updates
  mcp           Start zero-dependency stdio MCP server exposing the native \`bash\` tool
  path          Print resolved prebuilt bash.exe path
  skill-path    Print bundled SKILL.md path

Options:
  --prefix <dir>       Install root (default: ${defaultPrefix()})
  --from <dir>         Use local directory containing bash.exe & bwtools.exe
  --version <ver>      Target version for \`upgrade\` (e.g. v0.2.2 or latest)
  --check              Check for updates without installing (with \`upgrade\`)
  --force              Reinstall even if already on the target version (with \`upgrade\`)
  --offline            Skip online update check (with \`doctor\`)
  --cwd <dir>          Default working directory for \`mcp\`
  --tools-precedence <mode>
                       PATH precedence for bwtools in \`mcp\` (append|before-system32|prepend)
  --tools-first        Shorthand for \`--tools-precedence before-system32\` (with \`mcp\`)
  --max-concurrent <n> Max concurrent tool calls for \`mcp\` (default: 8)
  --skill-dir <dir>    Additional global skill directory (repeatable)
  --no-tools           Skip expanding the ${BWTOOLS_APPLETS.length} bwtools utilities
  --no-path            Skip modifying Windows User PATH
  --no-skill           Skip installing SKILL.md
  -h, --help           Show this help message`);
}

function parseArgs(argv) {
    const command = argv[0];
    const opts = {
        prefix: undefined,
        fromDir: undefined,
        version: undefined,
        cwd: undefined,
        toolsPrecedence: undefined,
        maxConcurrentCalls: undefined,
        checkOnly: false,
        force: false,
        offline: false,
        installTools: true,
        updatePath: true,
        installSkill: true,
        extraSkillDirs: [],
    };
    for (let i = 1; i < argv.length; i += 1) {
        const a = argv[i];
        if (a === '--prefix' && argv[i + 1]) {
            opts.prefix = argv[++i];
        } else if (a === '--from' && argv[i + 1]) {
            opts.fromDir = argv[++i];
        } else if (a === '--version' && argv[i + 1]) {
            opts.version = argv[++i];
        } else if (a === '--cwd' && argv[i + 1]) {
            opts.cwd = argv[++i];
        } else if (a === '--tools-precedence' && argv[i + 1]) {
            opts.toolsPrecedence = argv[++i];
        } else if (a === '--tools-first') {
            opts.toolsPrecedence = 'before-system32';
        } else if (a === '--max-concurrent' && argv[i + 1]) {
            const n = Number.parseInt(argv[++i], 10);
            if (!Number.isInteger(n) || n <= 0) {
                console.error(`rawbash: invalid --max-concurrent value '${argv[i]}'`);
                process.exit(2);
            }
            opts.maxConcurrentCalls = n;
        } else if (a === '--skill-dir' && argv[i + 1]) {
            opts.extraSkillDirs.push(argv[++i]);
        } else if (a === '--check') {
            opts.checkOnly = true;
        } else if (a === '--force') {
            opts.force = true;
        } else if (a === '--offline') {
            opts.offline = true;
        } else if (a === '--no-tools') {
            opts.installTools = false;
        } else if (a === '--no-path') {
            opts.updatePath = false;
        } else if (a === '--no-skill') {
            opts.installSkill = false;
        } else if (a === '-h' || a === '--help') {
            usage();
            process.exit(0);
        } else {
            console.error(`rawbash: unknown option '${a}'`);
            process.exit(2);
        }
    }
    return { command, opts };
}

async function main() {
    const argv = process.argv.slice(2);
    if (!argv.length || argv[0] === '-h' || argv[0] === '--help') {
        usage();
        process.exit(0);
    }

    const { command, opts } = parseArgs(argv);

    if (command === 'install') {
        const manifest = install(opts);
        console.log(`rawbash${manifest.version ? ` v${manifest.version}` : ''} installed successfully!`);
        console.log(`  Shell   : ${path.join(manifest.binDir, 'rawbash.exe')} (+ bash.exe)`);
        if (manifest.toolsDir) {
            console.log(`  Tools   : ${manifest.toolsDir} (${BWTOOLS_APPLETS.length} POSIX-style utilities, appended to User PATH)`);
        }
        if (manifest.mcpShim) {
            console.log(`  MCP     : ${manifest.mcpShim} (zero-dependency stdio MCP server; run on demand)`);
        }
        if (manifest.upgradeShim) {
            console.log(`  Upgrade : ${manifest.upgradeShim} (run \`rawbash-upgrade\` anytime)`);
        }
        if (manifest.pathEntries.length) {
            console.log('  PATH    : Updated HKCU:\\Environment\\Path (open a new terminal to use `rawbash` and `ls`)');
        }
        if (manifest.wslBashShadows) {
            console.log('  Note    : System32\\bash.exe (WSL) takes precedence over User PATH for `bash`; run `rawbash` directly.');
        }
        for (const sf of manifest.skillFiles) {
            console.log(`  Skill   : ${sf}`);
        }
    } else if (command === 'upgrade') {
        const res = await upgrade({
            prefix: opts.prefix,
            fromDir: opts.fromDir,
            version: opts.version,
            checkOnly: opts.checkOnly,
            force: opts.force,
            extraSkillDirs: opts.extraSkillDirs,
        });
        if (res.checkedOnly) {
            if (!res.ok) {
                console.error(`rawbash: update check failed: ${res.error}`);
                process.exit(1);
            }
            if (res.updateAvailable) {
                console.log(`Update available: v${res.current} -> v${res.latest}`);
                console.log('Run `npx @rawbash/cli upgrade`, `rawbash-upgrade`, or `winget upgrade rawbash`.');
            } else {
                console.log(`rawbash is up to date (${res.current ? `v${res.current}` : `latest v${res.latest}`}).`);
            }
        } else if (res.upToDate) {
            console.log(`rawbash is already up to date (v${res.version}). Pass --force to reinstall.`);
        } else {
            const fromLabel = res.previousVersion ? `v${res.previousVersion} -> ` : '';
            console.log(`rawbash upgraded successfully (${fromLabel}v${res.version || 'unknown'})!`);
            if (res.source) console.log(`  Source: ${res.source}`);
        }
    } else if (command === 'uninstall') {
        const res = uninstall(opts);
        console.log(`rawbash uninstalled from ${res.prefix}.`);
        for (const sf of res.removedSkills) {
            console.log(`  Removed skill: ${sf}`);
        }
        if (res.removedPathEntries.length) {
            console.log('  Cleaned User PATH entries.');
        }
    } else if (command === 'doctor') {
        const res = doctor(opts);
        console.log(`rawbash doctor (${res.prefix})`);
        for (const c of res.checks) {
            console.log(`  [${c.ok ? 'PASS' : 'FAIL'}] ${c.name}: ${c.detail}`);
        }
        const noCheck = opts.offline || process.env.RAWBASH_NO_UPDATE_CHECK === '1' || process.env.RAWBASH_NO_UPDATE_CHECK === 'true';
        if (!noCheck && res.version) {
            const upd = await checkForUpdate({ prefix: res.prefix, currentVersion: res.version, timeoutMs: 2500 });
            if (upd.ok && upd.updateAvailable) {
                console.log(`  [INFO] Update: v${upd.current} -> v${upd.latest} available (run \`npx @rawbash/cli upgrade\` or \`rawbash-upgrade\`)`);
            } else if (upd.ok) {
                console.log(`  [PASS] Version: v${res.version} (up to date)`);
            }
        }
        process.exit(res.ok ? 0 : 1);
    } else if (command === 'mcp') {
        let bashPath = null;
        let toolsDir = null;
        if (opts.fromDir) {
            const resolved = resolveBinaries({ fromDir: opts.fromDir });
            bashPath = resolved.bashPath;
            if (resolved.bwtoolsPath) {
                toolsDir = ensureToolsDir(undefined, { fromDir: opts.fromDir });
            }
        } else {
            try {
                const resolved = resolveBinaries();
                bashPath = resolved.bashPath;
                if (resolved.bwtoolsPath) {
                    toolsDir = ensureToolsDir(undefined);
                }
            } catch {
                // Fall back to installed %LOCALAPPDATA%\rawbash or PATH auto-detection.
            }
        }
        startMcpServer({
            bashPath,
            toolsDir,
            cwd: opts.cwd,
            toolsPrecedence: opts.toolsPrecedence,
            maxConcurrentCalls: opts.maxConcurrentCalls,
        });
    } else if (command === 'path') {
        const { bashPath } = resolveBinaries({ fromDir: opts.fromDir });
        console.log(bashPath);
    } else if (command === 'skill-path') {
        console.log(resolveSkillPath());
    } else {
        console.error(`rawbash: unknown command '${command}'`);
        usage();
        process.exit(2);
    }
}

main().catch((err) => {
    console.error(`rawbash: ${err.message}`);
    process.exit(1);
});
