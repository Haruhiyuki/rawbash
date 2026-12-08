#!/usr/bin/env node
import fs from 'node:fs';
import path from 'node:path';

const args = process.argv.slice(2);
let version = '';
let sha256 = '';
let outDir = '';
let repo = 'Haruhiyuki/rawbash';
let releaseDate = new Date().toISOString().slice(0, 10);

for (let i = 0; i < args.length; i += 1) {
    const a = args[i];
    if (a === '--version' && args[i + 1]) version = args[++i].replace(/^v/, '');
    else if (a === '--sha256' && args[i + 1]) sha256 = args[++i].trim().toUpperCase();
    else if (a === '--out' && args[i + 1]) outDir = path.resolve(args[++i]);
    else if (a === '--repo' && args[i + 1]) repo = args[++i];
    else if (a === '--date' && args[i + 1]) releaseDate = args[++i];
    else {
        console.error(`Usage: generate-winget-manifests.mjs --version <X.Y.Z> --sha256 <64-hex> --out <dir>`);
        process.exit(2);
    }
}

if (!/^\d+\.\d+\.\d+$/.test(version)) {
    console.error(`Invalid --version '${version}' (expected X.Y.Z)`);
    process.exit(2);
}
if (!/^[A-F0-9]{64}$/.test(sha256)) {
    console.error(`Invalid --sha256 '${sha256}' (expected 64 hex chars)`);
    process.exit(2);
}
if (!outDir) {
    console.error('Missing required --out <dir>');
    process.exit(2);
}

const packageId = 'Haruhiyuki.rawbash';
const tag = `v${version}`;
const installerUrl = `https://github.com/${repo}/releases/download/${tag}/rawbash-${tag}-win32-x64.zip`;
const schemaVer = '1.10.0';

const versionYaml = `# yaml-language-server: $schema=https://aka.ms/winget-manifest.version.${schemaVer}.schema.json

PackageIdentifier: ${packageId}
PackageVersion: ${version}
DefaultLocale: en-US
ManifestType: version
ManifestVersion: ${schemaVer}
`;

const installerYaml = `# yaml-language-server: $schema=https://aka.ms/winget-manifest.installer.${schemaVer}.schema.json

PackageIdentifier: ${packageId}
PackageVersion: ${version}
InstallerLocale: en-US
Platform:
- Windows.Desktop
MinimumOSVersion: 10.0.17763.0
InstallerType: zip
NestedInstallerType: portable
NestedInstallerFiles:
- RelativeFilePath: bash.exe
  PortableCommandAlias: rawbash
- RelativeFilePath: bwtools.exe
  PortableCommandAlias: bwtools
UpgradeBehavior: install
Commands:
- rawbash
- bwtools
ReleaseDate: ${releaseDate}
Installers:
- Architecture: x64
  InstallerUrl: ${installerUrl}
  InstallerSha256: ${sha256}
ManifestType: installer
ManifestVersion: ${schemaVer}
`;

const localeYaml = `# yaml-language-server: $schema=https://aka.ms/winget-manifest.defaultLocale.${schemaVer}.schema.json

PackageIdentifier: ${packageId}
PackageVersion: ${version}
PackageLocale: en-US
Publisher: Haruhiyuki
PublisherUrl: https://github.com/${repo.split('/')[0]}
PublisherSupportUrl: https://github.com/${repo}/issues
PackageName: rawbash
PackageUrl: https://github.com/${repo}
License: MIT
LicenseUrl: https://github.com/${repo}/blob/main/LICENSE
ShortDescription: Native Windows GNU Bash 5.2 compatible shell in C11 without WSL, Cygwin, or MSYS2.
Description: >-
  rawbash is a lightweight, native Win32 GNU Bash 5.2 compatible shell written from scratch
  in C11 with zero third-party runtime dependencies. It passes Windows paths untouched,
  cleans up child process trees automatically via Win32 Job Objects, and ships with bwtools
  providing 36 native POSIX-style utilities (awk, grep, find, sed, diff, sha256sum, timeout, etc.).
Moniker: rawbash
Tags:
- bash
- cli
- posix
- rawbash
- shell
- terminal
- unix
ReleaseNotesUrl: https://github.com/${repo}/releases/tag/${tag}
ManifestType: defaultLocale
ManifestVersion: ${schemaVer}
`;

fs.mkdirSync(outDir, { recursive: true });
fs.writeFileSync(path.join(outDir, `${packageId}.yaml`), versionYaml, 'utf8');
fs.writeFileSync(path.join(outDir, `${packageId}.installer.yaml`), installerYaml, 'utf8');
fs.writeFileSync(path.join(outDir, `${packageId}.locale.en-US.yaml`), localeYaml, 'utf8');
console.log(`Generated winget manifests (${schemaVer}) for ${packageId} ${version} in ${outDir}`);
