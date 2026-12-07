#!/usr/bin/env node
import path from 'node:path';
import { defaultPrefix, doctor, install, resolveBinaries, resolveSkillPath, uninstall } from '../index.js';

function usage() {
    console.log(`Usage: bash-win <command> [options]

Commands:
  install       Install native bash.exe, expand 28 bwtools utilities, configure
                User PATH, and install the global Agent Skill (SKILL.md)
  uninstall     Remove installed binaries, User PATH entries, and global Skills
  doctor        Check installed binaries, bwtools applets, PATH, and Skills
  path          Print resolved prebuilt bash.exe path
  skill-path    Print bundled SKILL.md path

Options:
  --prefix <dir>       Install root (default: ${defaultPrefix()})
  --from <dir>         Use local directory containing bash.exe & bwtools.exe
  --skill-dir <dir>    Additional global skill directory (repeatable)
  --no-tools           Skip expanding the 28 bwtools utilities
  --no-path            Skip modifying Windows User PATH
  --no-skill           Skip installing SKILL.md
  -h, --help           Show this help message`);
}

function parseArgs(argv) {
    const command = argv[0];
    const opts = {
        prefix: undefined,
        fromDir: undefined,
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
        } else if (a === '--skill-dir' && argv[i + 1]) {
            opts.extraSkillDirs.push(argv[++i]);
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
            console.error(`bash-win: unknown option '${a}'`);
            process.exit(2);
        }
    }
    return { command, opts };
}

try {
    const argv = process.argv.slice(2);
    if (!argv.length || argv[0] === '-h' || argv[0] === '--help') {
        usage();
        process.exit(0);
    }

    const { command, opts } = parseArgs(argv);

    if (command === 'install') {
        const manifest = install(opts);
        console.log('bash-win installed successfully!');
        console.log(`  Shell : ${path.join(manifest.binDir, 'bash.exe')} (alias: bwbash.exe)`);
        if (manifest.toolsDir) {
            console.log(`  Tools : ${manifest.toolsDir} (28 POSIX utilities, appended to User PATH)`);
        }
        if (manifest.pathEntries.length) {
            console.log('  PATH  : Updated HKCU:\\Environment\\Path (open a new terminal to use `bwbash` / `bash` and `ls`)');
        }
        if (manifest.wslBashShadows) {
            console.log('  Note  : System32\\bash.exe (WSL) takes precedence over User PATH for `bash`; run `bwbash` to always launch bash-win.');
        }
        for (const sf of manifest.skillFiles) {
            console.log(`  Skill : ${sf}`);
        }
    } else if (command === 'uninstall') {
        const res = uninstall(opts);
        console.log(`bash-win uninstalled from ${res.prefix}.`);
        for (const sf of res.removedSkills) {
            console.log(`  Removed skill: ${sf}`);
        }
        if (res.removedPathEntries.length) {
            console.log('  Cleaned User PATH entries.');
        }
    } else if (command === 'doctor') {
        const res = doctor(opts);
        console.log(`bash-win doctor (${res.prefix})`);
        for (const c of res.checks) {
            console.log(`  [${c.ok ? 'PASS' : 'FAIL'}] ${c.name}: ${c.detail}`);
        }
        process.exit(res.ok ? 0 : 1);
    } else if (command === 'path') {
        const { bashPath } = resolveBinaries({ fromDir: opts.fromDir });
        console.log(bashPath);
    } else if (command === 'skill-path') {
        console.log(resolveSkillPath());
    } else {
        console.error(`bash-win: unknown command '${command}'`);
        usage();
        process.exit(2);
    }
} catch (err) {
    console.error(`bash-win: ${err.message}`);
    process.exit(1);
}
