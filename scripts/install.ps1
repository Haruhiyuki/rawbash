<#
.SYNOPSIS
  One-command installer / upgrader / uninstaller for rawbash on Windows.
  Installs rawbash.exe (+ bash.exe) and bwtools.exe, expands the 36 bwtools
  utilities, configures User PATH (bin first, tools last), installs the
  rawbash-upgrade shortcut, and installs the global Agent Skill (SKILL.md).

.EXAMPLE
  irm https://raw.githubusercontent.com/Haruhiyuki/rawbash/main/scripts/install.ps1 | iex

.EXAMPLE
  .\scripts\install.ps1 -Upgrade

.EXAMPLE
  .\scripts\install.ps1 -CheckUpdate

.EXAMPLE
  .\scripts\install.ps1 -Uninstall
#>
[CmdletBinding()]
param(
    [string]$Prefix = (Join-Path $env:LOCALAPPDATA 'rawbash'),
    [string]$FromDir = '',
    [string]$Repo = 'Haruhiyuki/rawbash',
    [string]$Version = 'latest',
    [string[]]$SkillDir = @(),
    [switch]$NoTools,
    [switch]$NoPath,
    [switch]$NoSkill,
    [switch]$Upgrade,
    [switch]$CheckUpdate,
    [switch]$Force,
    [switch]$Uninstall,
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$ExtraArgs = @()
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# Allow POSIX-style flags when invoked via `rawbash-upgrade --check|--force|--version <v>`.
for ($i = 0; $i -lt $ExtraArgs.Count; $i++) {
    $a = $ExtraArgs[$i]
    switch ($a) {
        '--check' { $CheckUpdate = $true }
        '--force' { $Force = $true }
        '--version' {
            if ($i + 1 -ge $ExtraArgs.Count) { throw 'Missing value after --version' }
            $i++
            $Version = $ExtraArgs[$i]
        }
        '--prefix' {
            if ($i + 1 -ge $ExtraArgs.Count) { throw 'Missing value after --prefix' }
            $i++
            $Prefix = $ExtraArgs[$i]
        }
        '--from' {
            if ($i + 1 -ge $ExtraArgs.Count) { throw 'Missing value after --from' }
            $i++
            $FromDir = $ExtraArgs[$i]
        }
        '-h' { $showHelp = $true }
        '--help' { $showHelp = $true }
        default { throw "rawbash-upgrade: unknown option '$a'" }
    }
}
if (Get-Variable -Name showHelp -ErrorAction SilentlyContinue) {
    Write-Host 'Usage: rawbash-upgrade [--check] [--force] [--version <vX.Y.Z|latest>] [--prefix <dir>]'
    return
}

function Normalize-PathEntry([string]$p) {
    if ([string]::IsNullOrWhiteSpace($p)) { return '' }
    $trimmed = $p.Trim()
    if ($trimmed.Length -gt 3) { $trimmed = $trimmed.TrimEnd('\', '/') }
    return $trimmed
}

function Parse-Semver([string]$raw) {
    if ([string]::IsNullOrWhiteSpace($raw)) { return $null }
    if ($raw.Trim() -match '^v?(\d+)\.(\d+)\.(\d+)') {
        return [version]::new([int]$Matches[1], [int]$Matches[2], [int]$Matches[3])
    }
    return $null
}

function Get-InstalledVersion([string]$BinDir, [string]$ManifestPath) {
    $exe = Join-Path $BinDir 'rawbash.exe'
    if (Test-Path -LiteralPath $exe) {
        try {
            $out = (& $exe --version 2>&1 | Out-String)
            if ($LASTEXITCODE -eq 0 -and $out -match 'rawbash\s+(\d+\.\d+\.\d+)') {
                return $Matches[1]
            }
        } catch { }
    }
    if (Test-Path -LiteralPath $ManifestPath) {
        try {
            $m = Get-Content -LiteralPath $ManifestPath -Raw | ConvertFrom-Json
            if ($m.PSObject.Properties['version'] -and $m.version) {
                $v = Parse-Semver ([string]$m.version)
                if ($v) { return $v.ToString() }
            }
        } catch { }
    }
    return $null
}

function Write-UpdateCache([string]$RootDir, [string]$LatestVersion, [string]$Source = 'github') {
    $v = Parse-Semver $LatestVersion
    if (-not $v) { return }
    try {
        New-Item -ItemType Directory -Force -Path $RootDir | Out-Null
        $cachePath = Join-Path $RootDir 'update-check.json'
        $epoch = [int64][DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
        $obj = [ordered]@{
            latest    = $v.ToString()
            checkedAt = $epoch
            source    = $Source
        }
        $utf8NoBom = [System.Text.UTF8Encoding]::new($false)
        [System.IO.File]::WriteAllText($cachePath, ($obj | ConvertTo-Json -Compress) + "`n", $utf8NoBom)
    } catch { }
}

function Cleanup-OldItems([string]$Dir) {
    if (-not (Test-Path -LiteralPath $Dir)) { return }
    foreach ($item in (Get-ChildItem -LiteralPath $Dir -Filter '*.old' -Force -ErrorAction SilentlyContinue)) {
        try { Remove-Item -LiteralPath $item.FullName -Recurse -Force -ErrorAction Stop } catch { }
    }
}

function Copy-FileSafe([string]$Src, [string]$Dst) {
    try {
        Copy-Item -LiteralPath $Src -Destination $Dst -Force -ErrorAction Stop
        return
    } catch {
        if (-not (Test-Path -LiteralPath $Dst)) { throw }
    }
    $backup = "$Dst.$PID.old"
    if (Test-Path -LiteralPath $backup) {
        Remove-Item -LiteralPath $backup -Force -ErrorAction SilentlyContinue
    }
    Move-Item -LiteralPath $Dst -Destination $backup -Force
    Copy-Item -LiteralPath $Src -Destination $Dst -Force
    Remove-Item -LiteralPath $backup -Force -ErrorAction SilentlyContinue
}

function Link-FileSafe([string]$Target, [string]$LinkPath) {
    if (Test-Path -LiteralPath $LinkPath) {
        try {
            Remove-Item -LiteralPath $LinkPath -Force -ErrorAction Stop
        } catch {
            Move-Item -LiteralPath $LinkPath -Destination "$LinkPath.$PID.old" -Force
        }
    }
    try {
        New-Item -ItemType HardLink -Path $LinkPath -Target $Target | Out-Null
    } catch {
        Copy-FileSafe $Target $LinkPath
    }
}

function Broadcast-EnvChange {
    try {
        if (-not ('BashWinNative.User32' -as [type])) {
            Add-Type -Namespace 'BashWinNative' -Name 'User32' -MemberDefinition @'
[System.Runtime.InteropServices.DllImport("user32.dll", SetLastError = true, CharSet = System.Runtime.InteropServices.CharSet.Unicode)]
public static extern System.IntPtr SendMessageTimeoutW(
    System.IntPtr hWnd, uint Msg, System.UIntPtr wParam, string lParam,
    uint fuFlags, uint uTimeout, out System.UIntPtr lpdwResult);
'@
        }
        $res = [System.UIntPtr]::Zero
        [void][BashWinNative.User32]::SendMessageTimeoutW(
            [System.IntPtr]0xffff, 0x001A, [System.UIntPtr]::Zero, 'Environment', 0x0002, 5000, [ref]$res)
    } catch { }
}

function Update-UserPath {
    param(
        [string[]]$AddFront = @(),
        [string[]]$AddBack = @(),
        [string[]]$Remove = @()
    )
    $key = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('Environment', $true)
    if (-not $key) {
        $key = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey('Environment')
    }
    try {
        $raw = [string]$key.GetValue('Path', '', [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
        $kind = [Microsoft.Win32.RegistryValueKind]::ExpandString
        try { $kind = $key.GetValueKind('Path') } catch { $kind = [Microsoft.Win32.RegistryValueKind]::ExpandString }

        $drop = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
        foreach ($x in ($Remove + $AddFront + $AddBack)) {
            $n = Normalize-PathEntry $x
            if ($n) { [void]$drop.Add($n) }
        }

        $kept = New-Object 'System.Collections.Generic.List[string]'
        foreach ($entry in ($raw -split ';')) {
            $n = Normalize-PathEntry $entry
            if ($n -and -not $drop.Contains($n)) {
                $kept.Add($entry.Trim())
            }
        }

        $final = New-Object 'System.Collections.Generic.List[string]'
        foreach ($x in $AddFront) {
            $n = Normalize-PathEntry $x
            if ($n) { $final.Add($n) }
        }
        foreach ($x in $kept) { $final.Add($x) }
        foreach ($x in $AddBack) {
            $n = Normalize-PathEntry $x
            if ($n) { $final.Add($n) }
        }

        $newValue = ($final -join ';')
        if ($raw.EndsWith(';') -and $newValue -and -not $newValue.EndsWith(';')) { $newValue += ';' }
        $key.SetValue('Path', $newValue, $kind)
    } finally {
        $key.Close()
    }
    Broadcast-EnvChange
}

function Get-GlobalSkillTargets([string[]]$ExtraDirs) {
    $homeDir = $env:USERPROFILE
    if (-not $homeDir) { $homeDir = [Environment]::GetFolderPath('UserProfile') }

    $targets = New-Object 'System.Collections.Generic.List[string]'
    $seen = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
    $addTarget = {
        param([string]$dirPath)
        $norm = Normalize-PathEntry $dirPath
        if ($norm -and $seen.Add($norm)) { $targets.Add($norm) }
    }

    & $addTarget (Join-Path $homeDir '.agents\skills\rawbash')

    $candidates = @(
        @{ Parent = '.claude';              Rel = '.claude\skills\rawbash' },
        @{ Parent = '.codex';               Rel = '.codex\skills\rawbash' },
        @{ Parent = '.cursor';              Rel = '.cursor\skills\rawbash' },
        @{ Parent = '.gemini';              Rel = '.gemini\skills\rawbash' },
        @{ Parent = '.gemini\antigravity';  Rel = '.gemini\antigravity\skills\rawbash' },
        @{ Parent = '.gemini\config';       Rel = '.gemini\config\skills\rawbash' }
    )
    foreach ($c in $candidates) {
        if (Test-Path (Join-Path $homeDir $c.Parent)) {
            & $addTarget (Join-Path $homeDir $c.Rel)
        }
    }

    foreach ($extra in $ExtraDirs) {
        if ([string]::IsNullOrWhiteSpace($extra)) { continue }
        $resolved = [System.IO.Path]::GetFullPath($extra)
        if ((Split-Path -Leaf $resolved) -ieq 'rawbash') {
            & $addTarget $resolved
        } else {
            & $addTarget (Join-Path $resolved 'rawbash')
        }
    }

    return ,$targets.ToArray()
}

function Resolve-SkillContent([string]$SourceDir) {
    $candidates = @()
    if ($SourceDir) {
        $candidates += (Join-Path $SourceDir 'SKILL.md')
        $candidates += (Join-Path $SourceDir 'skills\rawbash\SKILL.md')
    }
    if ($PSScriptRoot) {
        $repoRoot = Split-Path -Parent $PSScriptRoot
        $candidates += (Join-Path $repoRoot 'skills\rawbash\SKILL.md')
    }
    foreach ($c in $candidates) {
        if (Test-Path -LiteralPath $c) {
            return [System.IO.File]::ReadAllText($c, [System.Text.UTF8Encoding]::new($false))
        }
    }
    $rawUrl = "https://raw.githubusercontent.com/$Repo/main/skills/rawbash/SKILL.md"
    return (Invoke-WebRequest -UseBasicParsing -Uri $rawUrl).Content
}

$Prefix = [System.IO.Path]::GetFullPath($Prefix)
$binDir = Join-Path $Prefix 'bin'
$toolsDir = Join-Path $Prefix 'tools'
$scriptsDir = Join-Path $Prefix 'scripts'
$manifestPath = Join-Path $Prefix 'install-manifest.json'
$updateCachePath = Join-Path $Prefix 'update-check.json'

if ($Uninstall) {
    Write-Host "Uninstalling rawbash from $Prefix ..."
    $pathRemovals = @($binDir, $toolsDir)
    $skillFiles = @()
    $ownedFiles = New-Object 'System.Collections.Generic.List[string]'
    if (Test-Path -LiteralPath $manifestPath) {
        try {
            $m = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
            if ($m.pathEntries) { $pathRemovals = @($m.pathEntries) }
            if ($m.skillFiles) { $skillFiles = @($m.skillFiles) }
            if ($m.PSObject.Properties['mcpFiles'] -and $m.mcpFiles) {
                foreach ($mf in @($m.mcpFiles)) {
                    if ($mf) { $ownedFiles.Add([string]$mf) }
                }
            }
            if ($m.PSObject.Properties['mcpServer'] -and $m.mcpServer) { $ownedFiles.Add([string]$m.mcpServer) }
            if ($m.PSObject.Properties['upgradeScript'] -and $m.upgradeScript) { $ownedFiles.Add([string]$m.upgradeScript) }
        } catch { }
    } else {
        foreach ($d in (Get-GlobalSkillTargets $SkillDir)) {
            $sf = Join-Path $d 'SKILL.md'
            if (Test-Path -LiteralPath $sf) { $skillFiles += $sf }
        }
        $defaultScript = Join-Path $scriptsDir 'install.ps1'
        if (Test-Path -LiteralPath $defaultScript) { $ownedFiles.Add($defaultScript) }
    }

    foreach ($sf in $skillFiles) {
        if (Test-Path -LiteralPath $sf) {
            Remove-Item -LiteralPath $sf -Force
            $parent = Split-Path -Parent $sf
            if ((Test-Path -LiteralPath $parent) -and @(Get-ChildItem -LiteralPath $parent -Force).Count -eq 0) {
                Remove-Item -LiteralPath $parent -Force
            }
            Write-Host "  Removed skill: $sf"
        }
    }

    if (-not $NoPath) {
        Update-UserPath -Remove $pathRemovals
        Write-Host '  Cleaned User PATH entries'
    }

    foreach ($of in $ownedFiles) {
        if (Test-Path -LiteralPath $of) {
            Remove-Item -LiteralPath $of -Force
            $parent = Split-Path -Parent $of
            if ((Test-Path -LiteralPath $parent) -and @(Get-ChildItem -LiteralPath $parent -Force).Count -eq 0) {
                Remove-Item -LiteralPath $parent -Force
            }
        }
    }
    if (Test-Path -LiteralPath $updateCachePath) {
        Remove-Item -LiteralPath $updateCachePath -Force
    }
    Cleanup-OldItems $Prefix
    foreach ($dir in @($toolsDir, $binDir)) {
        if (Test-Path -LiteralPath $dir) {
            Remove-Item -LiteralPath $dir -Recurse -Force
        }
    }
    if (Test-Path -LiteralPath $manifestPath) {
        Remove-Item -LiteralPath $manifestPath -Force
    }
    if ((Test-Path -LiteralPath $Prefix) -and @(Get-ChildItem -LiteralPath $Prefix -Force).Count -eq 0) {
        Remove-Item -LiteralPath $Prefix -Force
    }
    Write-Host 'rawbash uninstalled cleanly.'
    return
}

$previousVersion = Get-InstalledVersion $binDir $manifestPath

if ($CheckUpdate) {
    $apiUrl = "https://api.github.com/repos/$Repo/releases/latest"
    $release = Invoke-RestMethod -Headers @{ 'User-Agent' = 'rawbash-installer' } -Uri $apiUrl
    $latestVer = Parse-Semver ([string]$release.tag_name)
    if (-not $latestVer) { throw "Could not parse release tag '$($release.tag_name)'" }
    Write-UpdateCache $Prefix $latestVer.ToString() 'github'
    $curVer = Parse-Semver $previousVersion
    if ($curVer -and $latestVer -gt $curVer) {
        Write-Host "Update available: v$($curVer.ToString()) -> v$($latestVer.ToString())" -ForegroundColor Yellow
        Write-Host "Run 'rawbash-upgrade', 'npx @rawbash/cli upgrade', or 'winget upgrade rawbash'."
    } else {
        $label = if ($curVer) { "v$($curVer.ToString())" } else { "latest v$($latestVer.ToString())" }
        Write-Host "rawbash is up to date ($label)." -ForegroundColor Green
    }
    return
}

# Preserve previous install options during -Upgrade when flags were not explicitly set.
if ($Upgrade -and (Test-Path -LiteralPath $manifestPath)) {
    try {
        $prevManifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
        if (-not $PSBoundParameters.ContainsKey('NoTools') -and $null -eq $prevManifest.toolsDir) { $NoTools = $true }
        if (-not $PSBoundParameters.ContainsKey('NoPath') -and @($prevManifest.pathEntries).Count -eq 0) { $NoPath = $true }
        if (-not $PSBoundParameters.ContainsKey('NoSkill') -and @($prevManifest.skillFiles).Count -eq 0) { $NoSkill = $true }
    } catch { }
}

$arch = $env:PROCESSOR_ARCHITECTURE
if ($arch -and $arch -ne 'AMD64' -and $arch -ne 'x86_64') {
    Write-Warning "Detected architecture '$arch'. Prebuilt release binaries currently target win32-x64."
}

$tempStage = $null
try {
    $srcDir = ''
    if ($FromDir) {
        $srcDir = [System.IO.Path]::GetFullPath($FromDir)
        if (-not (Test-Path -LiteralPath (Join-Path $srcDir 'bash.exe'))) {
            throw "bash.exe not found in -FromDir '$srcDir'"
        }
    } else {
        $tempStage = Join-Path ([System.IO.Path]::GetTempPath()) ("rawbash-install-" + [Guid]::NewGuid().ToString('N'))
        New-Item -ItemType Directory -Force -Path $tempStage | Out-Null

        $apiUrl = if ($Version -eq 'latest') {
            "https://api.github.com/repos/$Repo/releases/latest"
        } else {
            $tag = if ($Version.StartsWith('v')) { $Version } else { "v$Version" }
            "https://api.github.com/repos/$Repo/releases/tags/$tag"
        }
        Write-Host "Fetching release metadata from $Repo ($Version)..."
        $release = Invoke-RestMethod -Headers @{ 'User-Agent' = 'rawbash-installer' } -Uri $apiUrl
        $targetVer = Parse-Semver ([string]$release.tag_name)
        if ($targetVer) {
            Write-UpdateCache $Prefix $targetVer.ToString() 'github'
        }
        if ($Upgrade -and -not $Force -and $targetVer) {
            $curVer = Parse-Semver $previousVersion
            if ($curVer -and $targetVer -le $curVer) {
                Write-Host "rawbash is already up to date (v$($curVer.ToString())). Pass --force to reinstall." -ForegroundColor Green
                return
            }
        }

        $zipAsset = $release.assets | Where-Object { $_.name -match 'win32-x64\.zip$' } | Select-Object -First 1
        if (-not $zipAsset) {
            throw "No win32-x64.zip asset found in release '$($release.tag_name)'."
        }
        $zipFile = Join-Path $tempStage $zipAsset.name
        Write-Host "Downloading $($zipAsset.name)..."
        Invoke-WebRequest -UseBasicParsing -Uri $zipAsset.browser_download_url -OutFile $zipFile

        $sumAsset = $release.assets | Where-Object { $_.name -eq 'SHA256SUMS.txt' } | Select-Object -First 1
        if ($sumAsset) {
            $sumFile = Join-Path $tempStage 'SHA256SUMS.txt'
            Invoke-WebRequest -UseBasicParsing -Uri $sumAsset.browser_download_url -OutFile $sumFile
            $expected = (Get-Content -LiteralPath $sumFile | Where-Object { $_ -match ([regex]::Escape($zipAsset.name) + '$') } | Select-Object -First 1)
            if ($expected) {
                $expectedHash = ($expected -split '\s+')[0].ToLowerInvariant()
                $actualHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $zipFile).Hash.ToLowerInvariant()
                if ($expectedHash -ne $actualHash) {
                    throw "SHA-256 mismatch for $($zipAsset.name): expected $expectedHash, got $actualHash"
                }
                Write-Host "Verified SHA-256: $actualHash"
            }
        }

        $extractDir = Join-Path $tempStage 'extracted'
        Expand-Archive -LiteralPath $zipFile -DestinationPath $extractDir -Force
        $srcDir = $extractDir
    }

    $srcBash = Join-Path $srcDir 'bash.exe'
    $srcBwtools = Join-Path $srcDir 'bwtools.exe'
    if (-not (Test-Path -LiteralPath $srcBash)) { throw "Missing bash.exe in $srcDir" }
    if (-not $NoTools -and -not (Test-Path -LiteralPath $srcBwtools)) { throw "Missing bwtools.exe in $srcDir" }

    New-Item -ItemType Directory -Force -Path $binDir | Out-Null
    Cleanup-OldItems $binDir
    Cleanup-OldItems $Prefix
    $destRawbash = Join-Path $binDir 'rawbash.exe'
    $destBash = Join-Path $binDir 'bash.exe'
    $destBwtools = Join-Path $binDir 'bwtools.exe'
    Copy-FileSafe $srcBash $destRawbash
    Link-FileSafe $destRawbash $destBash
    if (Test-Path -LiteralPath $srcBwtools) {
        Copy-FileSafe $srcBwtools $destBwtools
    }

    # Install local rawbash-upgrade shortcut (self-copy if run from a file, else skip gracefully).
    $installedUpgradeScript = $null
    $installedUpgradeShim = $null
    $selfScript = $MyInvocation.MyCommand.Path
    $destScript = Join-Path $scriptsDir 'install.ps1'
    if ($selfScript -and (Test-Path -LiteralPath $selfScript)) {
        New-Item -ItemType Directory -Force -Path $scriptsDir | Out-Null
        if ([System.IO.Path]::GetFullPath($selfScript) -ine [System.IO.Path]::GetFullPath($destScript)) {
            Copy-Item -LiteralPath $selfScript -Destination $destScript -Force
        }
        $installedUpgradeScript = $destScript
    } elseif (Test-Path -LiteralPath $destScript) {
        $installedUpgradeScript = $destScript
    }
    if ($installedUpgradeScript) {
        $upgradeShim = Join-Path $binDir 'rawbash-upgrade.cmd'
        $shimBody = "@echo off`r`npowershell.exe -NoProfile -ExecutionPolicy Bypass -File `"%~dp0..\scripts\install.ps1`" -Upgrade %*`r`n"
        [System.IO.File]::WriteAllText($upgradeShim, $shimBody, [System.Text.Encoding]::ASCII)
        $installedUpgradeShim = $upgradeShim
    }

    $installedTools = $false
    if (-not $NoTools) {
        $stagingTools = "$toolsDir.$PID.new"
        if (Test-Path -LiteralPath $stagingTools) { Remove-Item -LiteralPath $stagingTools -Recurse -Force }
        & $destBwtools --install $stagingTools
        if ($LASTEXITCODE -ne 0) {
            Remove-Item -LiteralPath $stagingTools -Recurse -Force -ErrorAction SilentlyContinue
            throw "bwtools.exe --install failed with exit code $LASTEXITCODE"
        }
        $backupTools = $null
        if (Test-Path -LiteralPath $toolsDir) {
            $backupTools = "$toolsDir.$PID.old"
            if (Test-Path -LiteralPath $backupTools) { Remove-Item -LiteralPath $backupTools -Recurse -Force -ErrorAction SilentlyContinue }
            Move-Item -LiteralPath $toolsDir -Destination $backupTools -Force
        }
        try {
            Move-Item -LiteralPath $stagingTools -Destination $toolsDir -Force
        } catch {
            if ($backupTools -and (Test-Path -LiteralPath $backupTools) -and -not (Test-Path -LiteralPath $toolsDir)) {
                Move-Item -LiteralPath $backupTools -Destination $toolsDir -Force -ErrorAction SilentlyContinue
            }
            throw
        }
        if ($backupTools) {
            Remove-Item -LiteralPath $backupTools -Recurse -Force -ErrorAction SilentlyContinue
        }
        $installedTools = $true
    }

    $pathEntries = @($binDir)
    if ($installedTools) { $pathEntries += $toolsDir }
    if (-not $NoPath) {
        $back = if ($installedTools) { @($toolsDir) } else { @() }
        Update-UserPath -AddFront @($binDir) -AddBack $back
    }

    $installedSkills = New-Object 'System.Collections.Generic.List[string]'
    if (-not $NoSkill) {
        $skillText = Resolve-SkillContent $srcDir
        $utf8NoBom = [System.Text.UTF8Encoding]::new($false)
        foreach ($dir in (Get-GlobalSkillTargets $SkillDir)) {
            New-Item -ItemType Directory -Force -Path $dir | Out-Null
            $dest = Join-Path $dir 'SKILL.md'
            [System.IO.File]::WriteAllText($dest, $skillText, $utf8NoBom)
            $installedSkills.Add($dest)
        }
    }

    $installedVersion = Get-InstalledVersion $binDir $manifestPath
    $prevMcpServer = $null
    $prevMcpFiles = @()
    if (Test-Path -LiteralPath $manifestPath) {
        try {
            $pm = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
            if ($pm.PSObject.Properties['mcpServer'] -and $pm.mcpServer) { $prevMcpServer = [string]$pm.mcpServer }
            if ($pm.PSObject.Properties['mcpFiles'] -and $pm.mcpFiles) { $prevMcpFiles = @($pm.mcpFiles) }
        } catch { }
    }
    $manifest = [ordered]@{
        schema        = 1
        version       = $installedVersion
        prefix        = $Prefix
        binDir        = $binDir
        toolsDir      = if ($installedTools) { $toolsDir } else { $null }
        mcpServer     = $prevMcpServer
        mcpFiles      = @($prevMcpFiles)
        upgradeShim   = $installedUpgradeShim
        upgradeScript = $installedUpgradeScript
        pathEntries   = if ($NoPath) { @() } else { $pathEntries }
        skillFiles    = @($installedSkills.ToArray())
        installedAt   = (Get-Date).ToUniversalTime().ToString('o')
    }
    $utf8NoBom = [System.Text.UTF8Encoding]::new($false)
    [System.IO.File]::WriteAllText($manifestPath, ($manifest | ConvertTo-Json -Depth 4), $utf8NoBom)
    if ($installedVersion) {
        Write-UpdateCache $Prefix $installedVersion 'install'
    }

    # Post-install verification
    $verifyOut = & $destRawbash -c 'echo ok'
    if ($LASTEXITCODE -ne 0 -or ($verifyOut -join '').Trim() -ne 'ok') {
        throw "Post-install self-check failed for rawbash.exe (exit=$LASTEXITCODE)"
    }
    if ($installedTools) {
        $oldPath = $env:PATH
        try {
            $env:PATH = "$binDir;$oldPath;$toolsDir"
            $toolsCheck = & $destRawbash -c 'ls --help >/dev/null && echo tools-ok'
            if ($LASTEXITCODE -ne 0 -or ($toolsCheck -join '').Trim() -ne 'tools-ok') {
                throw "Post-install self-check failed for bwtools (exit=$LASTEXITCODE)"
            }
        } finally {
            $env:PATH = $oldPath
        }
    }

    Write-Host ''
    if ($Upgrade) {
        $fromLabel = if ($previousVersion) { "v$previousVersion -> " } else { '' }
        Write-Host "rawbash upgraded successfully (${fromLabel}v$installedVersion)!" -ForegroundColor Green
    } else {
        Write-Host "rawbash v$installedVersion installed successfully!" -ForegroundColor Green
    }
    Write-Host "  Shell   : $destRawbash (+ bash.exe)"
    if ($installedTools) {
        Write-Host "  Tools   : $toolsDir (36 POSIX-style utilities, appended to User PATH)"
    }
    if ($installedUpgradeShim) {
        Write-Host "  Upgrade : $installedUpgradeShim (run ``rawbash-upgrade`` anytime)"
    }
    if (-not $NoPath) {
        Write-Host '  PATH    : Updated HKCU:\Environment\Path (open a new terminal to use `rawbash` and `ls`)'
    }
    if (Test-Path -LiteralPath (Join-Path $env:SystemRoot 'System32\bash.exe')) {
        Write-Host '  Note    : System32\bash.exe (WSL) takes precedence over User PATH for `bash`; run `rawbash` directly.'
    }
    foreach ($sf in $installedSkills) {
        Write-Host "  Skill   : $sf"
    }
} finally {
    if ($tempStage -and (Test-Path -LiteralPath $tempStage)) {
        Remove-Item -LiteralPath $tempStage -Recurse -Force -ErrorAction SilentlyContinue
    }
}
