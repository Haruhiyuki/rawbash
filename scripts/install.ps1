<#
.SYNOPSIS
  One-command installer / uninstaller for bash-win on Windows.
  Installs bash.exe + bwtools.exe, expands the 28 bwtools utilities,
  configures User PATH (bin first, tools last), and installs the global
  Agent Skill (SKILL.md).

.EXAMPLE
  irm https://raw.githubusercontent.com/Haruhiyuki/bash-win/main/scripts/install.ps1 | iex

.EXAMPLE
  .\scripts\install.ps1 -FromDir .\out

.EXAMPLE
  .\scripts\install.ps1 -Uninstall
#>
[CmdletBinding()]
param(
    [string]$Prefix = (Join-Path $env:LOCALAPPDATA 'bash-win'),
    [string]$FromDir = '',
    [string]$Repo = 'Haruhiyuki/bash-win',
    [string]$Version = 'latest',
    [string[]]$SkillDir = @(),
    [switch]$NoTools,
    [switch]$NoPath,
    [switch]$NoSkill,
    [switch]$Uninstall
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Normalize-PathEntry([string]$p) {
    if ([string]::IsNullOrWhiteSpace($p)) { return '' }
    $trimmed = $p.Trim()
    if ($trimmed.Length -gt 3) { $trimmed = $trimmed.TrimEnd('\', '/') }
    return $trimmed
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
    } catch {
        # Best-effort broadcast; new terminals will still read HKCU:\Environment.
    }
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

    # Universal cross-agent global skill directory (agentskills.io / npx skills / Codex / Antigravity)
    & $addTarget (Join-Path $homeDir '.agents\skills\bash-win')

    # Auto-detect installed agent homes without creating unused top-level dotdirs
    $candidates = @(
        @{ Parent = '.claude';              Rel = '.claude\skills\bash-win' },
        @{ Parent = '.codex';               Rel = '.codex\skills\bash-win' },
        @{ Parent = '.cursor';              Rel = '.cursor\skills\bash-win' },
        @{ Parent = '.gemini\antigravity';  Rel = '.gemini\antigravity\skills\bash-win' },
        @{ Parent = '.gemini\config';       Rel = '.gemini\config\skills\bash-win' }
    )
    foreach ($c in $candidates) {
        if (Test-Path (Join-Path $homeDir $c.Parent)) {
            & $addTarget (Join-Path $homeDir $c.Rel)
        }
    }

    foreach ($extra in $ExtraDirs) {
        if ([string]::IsNullOrWhiteSpace($extra)) { continue }
        $resolved = [System.IO.Path]::GetFullPath($extra)
        if ((Split-Path -Leaf $resolved) -ieq 'bash-win') {
            & $addTarget $resolved
        } else {
            & $addTarget (Join-Path $resolved 'bash-win')
        }
    }

    return ,$targets.ToArray()
}

function Resolve-SkillContent([string]$SourceDir) {
    $candidates = @()
    if ($SourceDir) {
        $candidates += (Join-Path $SourceDir 'SKILL.md')
        $candidates += (Join-Path $SourceDir 'skills\bash-win\SKILL.md')
    }
    if ($PSScriptRoot) {
        $repoRoot = Split-Path -Parent $PSScriptRoot
        $candidates += (Join-Path $repoRoot 'skills\bash-win\SKILL.md')
    }
    foreach ($c in $candidates) {
        if (Test-Path -LiteralPath $c) {
            return [System.IO.File]::ReadAllText($c, [System.Text.UTF8Encoding]::new($false))
        }
    }
    $rawUrl = "https://raw.githubusercontent.com/$Repo/main/skills/bash-win/SKILL.md"
    return (Invoke-WebRequest -UseBasicParsing -Uri $rawUrl).Content
}

$Prefix = [System.IO.Path]::GetFullPath($Prefix)
$binDir = Join-Path $Prefix 'bin'
$toolsDir = Join-Path $Prefix 'tools'
$manifestPath = Join-Path $Prefix 'install-manifest.json'

if ($Uninstall) {
    Write-Host "Uninstalling bash-win from $Prefix ..."
    $pathRemovals = @($binDir, $toolsDir)
    $skillFiles = @()
    if (Test-Path -LiteralPath $manifestPath) {
        try {
            $m = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
            if ($m.pathEntries) { $pathRemovals = @($m.pathEntries) }
            if ($m.skillFiles) { $skillFiles = @($m.skillFiles) }
        } catch { }
    } else {
        foreach ($d in (Get-GlobalSkillTargets $SkillDir)) {
            $sf = Join-Path $d 'SKILL.md'
            if (Test-Path -LiteralPath $sf) { $skillFiles += $sf }
        }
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
    Write-Host 'bash-win uninstalled cleanly.'
    return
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
        $tempStage = Join-Path ([System.IO.Path]::GetTempPath()) ("bash-win-install-" + [Guid]::NewGuid().ToString('N'))
        New-Item -ItemType Directory -Force -Path $tempStage | Out-Null

        $apiUrl = if ($Version -eq 'latest') {
            "https://api.github.com/repos/$Repo/releases/latest"
        } else {
            "https://api.github.com/repos/$Repo/releases/tags/$Version"
        }
        Write-Host "Fetching release metadata from $Repo ($Version)..."
        $release = Invoke-RestMethod -Headers @{ 'User-Agent' = 'bash-win-installer' } -Uri $apiUrl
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
    $destBash = Join-Path $binDir 'bash.exe'
    $destBwbash = Join-Path $binDir 'bwbash.exe'
    Copy-Item -LiteralPath $srcBash -Destination $destBash -Force
    if (Test-Path -LiteralPath $destBwbash) { Remove-Item -LiteralPath $destBwbash -Force }
    try {
        New-Item -ItemType HardLink -Path $destBwbash -Target $destBash | Out-Null
    } catch {
        Copy-Item -LiteralPath $destBash -Destination $destBwbash -Force
    }
    if (Test-Path -LiteralPath $srcBwtools) {
        Copy-Item -LiteralPath $srcBwtools -Destination (Join-Path $binDir 'bwtools.exe') -Force
    }

    $installedTools = $false
    if (-not $NoTools) {
        if (Test-Path -LiteralPath $toolsDir) {
            Remove-Item -LiteralPath $toolsDir -Recurse -Force
        }
        & (Join-Path $binDir 'bwtools.exe') --install $toolsDir
        if ($LASTEXITCODE -ne 0) {
            throw "bwtools.exe --install failed with exit code $LASTEXITCODE"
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

    $manifest = [ordered]@{
        schema      = 1
        prefix      = $Prefix
        binDir      = $binDir
        toolsDir    = if ($installedTools) { $toolsDir } else { $null }
        pathEntries = if ($NoPath) { @() } else { $pathEntries }
        skillFiles  = @($installedSkills.ToArray())
        installedAt = (Get-Date).ToUniversalTime().ToString('o')
    }
    $utf8NoBom = [System.Text.UTF8Encoding]::new($false)
    [System.IO.File]::WriteAllText($manifestPath, ($manifest | ConvertTo-Json -Depth 4), $utf8NoBom)

    # Post-install verification
    $verifyOut = & (Join-Path $binDir 'bash.exe') -c 'echo ok'
    if ($LASTEXITCODE -ne 0 -or ($verifyOut -join '').Trim() -ne 'ok') {
        throw "Post-install self-check failed for bash.exe (exit=$LASTEXITCODE)"
    }
    if ($installedTools) {
        $oldPath = $env:PATH
        try {
            $env:PATH = "$binDir;$oldPath;$toolsDir"
            $toolsCheck = & (Join-Path $binDir 'bash.exe') -c 'ls --help >/dev/null && echo tools-ok'
            if ($LASTEXITCODE -ne 0 -or ($toolsCheck -join '').Trim() -ne 'tools-ok') {
                throw "Post-install self-check failed for bwtools (exit=$LASTEXITCODE)"
            }
        } finally {
            $env:PATH = $oldPath
        }
    }

    Write-Host ''
    Write-Host 'bash-win installed successfully!' -ForegroundColor Green
    Write-Host "  Shell : $(Join-Path $binDir 'bash.exe') (alias: bwbash.exe)"
    if ($installedTools) {
        Write-Host "  Tools : $toolsDir (28 POSIX utilities, appended to User PATH)"
    }
    if (-not $NoPath) {
        Write-Host '  PATH  : Updated HKCU:\Environment\Path (open a new terminal to use `bwbash` / `bash` and `ls`)'
    }
    if (Test-Path -LiteralPath (Join-Path $env:SystemRoot 'System32\bash.exe')) {
        Write-Host '  Note  : System32\bash.exe (WSL) takes precedence over User PATH for `bash`; run `bwbash` to always launch bash-win.'
    }
    foreach ($sf in $installedSkills) {
        Write-Host "  Skill : $sf"
    }
} finally {
    if ($tempStage -and (Test-Path -LiteralPath $tempStage)) {
        Remove-Item -LiteralPath $tempStage -Recurse -Force -ErrorAction SilentlyContinue
    }
}
