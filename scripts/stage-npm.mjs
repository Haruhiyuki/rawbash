#!/usr/bin/env node
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const args = process.argv.slice(2);

let binDir = path.join(root, 'out');
let version = null;
for (let i = 0; i < args.length; i += 1) {
    if (args[i] === '--bin-dir' && args[i + 1]) {
        binDir = path.resolve(args[++i]);
    } else if (args[i] === '--version' && args[i + 1]) {
        version = args[++i].replace(/^v/, '');
    } else {
        console.error(`Unknown argument: ${args[i]}`);
        process.exit(2);
    }
}

const mainPkgDir = path.join(root, 'packages', 'rawbash');
const win64PkgDir = path.join(root, 'packages', 'win32-x64');

function copyRequired(src, dst) {
    if (!fs.existsSync(src)) {
        throw new Error(`Missing required file: ${src}`);
    }
    fs.mkdirSync(path.dirname(dst), { recursive: true });
    fs.copyFileSync(src, dst);
}

copyRequired(path.join(binDir, 'bash.exe'), path.join(win64PkgDir, 'bin', 'bash.exe'));
copyRequired(path.join(binDir, 'bwtools.exe'), path.join(win64PkgDir, 'bin', 'bwtools.exe'));
copyRequired(path.join(root, 'LICENSE'), path.join(win64PkgDir, 'LICENSE'));

copyRequired(path.join(root, 'skills', 'rawbash', 'SKILL.md'), path.join(mainPkgDir, 'skills', 'rawbash', 'SKILL.md'));
copyRequired(path.join(root, 'scripts', 'install.ps1'), path.join(mainPkgDir, 'scripts', 'install.ps1'));
copyRequired(path.join(root, 'LICENSE'), path.join(mainPkgDir, 'LICENSE'));
copyRequired(path.join(root, 'README.md'), path.join(mainPkgDir, 'README.md'));

if (version) {
    for (const pkgFile of [path.join(mainPkgDir, 'package.json'), path.join(win64PkgDir, 'package.json')]) {
        const pkg = JSON.parse(fs.readFileSync(pkgFile, 'utf8'));
        pkg.version = version;
        if (pkg.optionalDependencies && pkg.optionalDependencies['@rawbash/win32-x64']) {
            pkg.optionalDependencies['@rawbash/win32-x64'] = version;
        }
        fs.writeFileSync(pkgFile, `${JSON.stringify(pkg, null, 2)}\n`, 'utf8');
    }
}

console.log(`Staged npm packages from ${binDir}${version ? ` (version ${version})` : ''}.`);
