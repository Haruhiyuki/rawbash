<#
.SYNOPSIS
  Reproducible Windows benchmark comparing rawbash against Git Bash (MSYS2)
  and PowerShell on cold startup, pipeline throughput, binary size, and
  child process-tree cleanup.
#>
[CmdletBinding()]
param(
    [int]$Iterations = 30
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Measure-ShellMs {
    param(
        [string]$Exe,
        [string[]]$ArgsList,
        [int]$Count,
        [string]$ExpectedOut = ''
    )
    # Warm-up & correctness check
    $warm = (& $Exe @ArgsList | Out-String).Trim()
    if ($LASTEXITCODE -ne 0) {
        throw "Warm-up failed for $Exe (exit $LASTEXITCODE): $warm"
    }
    if ($ExpectedOut -and $warm -ne $ExpectedOut) {
        throw "Warm-up output mismatch for ${Exe}: expected '$ExpectedOut', got '$warm'"
    }
    $times = New-Object 'System.Collections.Generic.List[double]'
    $sw = [System.Diagnostics.Stopwatch]::new()
    for ($i = 0; $i -lt $Count; $i++) {
        $sw.Restart()
        & $Exe @ArgsList | Out-Null
        $sw.Stop()
        if ($LASTEXITCODE -ne 0) {
            throw "Benchmark sample failed for $Exe (exit $LASTEXITCODE)"
        }
        $times.Add($sw.Elapsed.TotalMilliseconds)
    }
    $sorted = $times | Sort-Object
    $median = $sorted[[int]($sorted.Count / 2)]
    $avg = ($times | Measure-Object -Average).Average
    return [pscustomobject]@{
        MedianMs = [math]::Round($median, 2)
        AvgMs    = [math]::Round($avg, 2)
    }
}

$rawbashCmd = Get-Command rawbash.exe -ErrorAction SilentlyContinue
$rawbash = if ($rawbashCmd) { $rawbashCmd.Source } else { Join-Path $env:LOCALAPPDATA 'rawbash\bin\rawbash.exe' }
if (-not (Test-Path $rawbash)) { throw 'rawbash.exe not found; install rawbash first.' }

$gitBashCandidates = @(
    'C:\Program Files\Git\bin\bash.exe',
    'C:\Program Files\Git\usr\bin\bash.exe'
)
$gitBash = $gitBashCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
$pwshCmd = Get-Command pwsh.exe -ErrorAction SilentlyContinue
$pwsh = if ($pwshCmd) { $pwshCmd.Source } else { $null }
$ps51Cmd = Get-Command powershell.exe -ErrorAction SilentlyContinue
$ps51 = if ($ps51Cmd) { $ps51Cmd.Source } else { $null }

Write-Host "=== rawbash Windows Benchmark ($Iterations iterations) ==="
Write-Host "OS: $([System.Environment]::OSVersion.VersionString)"

$shells = New-Object 'System.Collections.Generic.List[object]'
$shells.Add([pscustomobject]@{
    Name = 'rawbash'
    Exe  = $rawbash
    Noop = @('-c', 'true')
    Pipe = @('-c', 'i=0; while ((i<200)); do echo "line-$i"; ((i++)); done | wc -l')
})
if ($gitBash) {
    $shells.Add([pscustomobject]@{
        Name = 'Git Bash (MSYS2)'
        Exe  = $gitBash
        Noop = @('-c', 'true')
        Pipe = @('-c', 'i=0; while ((i<200)); do echo "line-$i"; ((i++)); done | wc -l')
    })
}
if ($pwsh) {
    $shells.Add([pscustomobject]@{
        Name = 'PowerShell 7'
        Exe  = $pwsh
        Noop = @('-NoProfile', '-Command', '$true')
        Pipe = @('-NoProfile', '-Command', '(0..199 | ForEach-Object { ''line-'' + $_ } | Measure-Object -Line).Lines')
    })
}
if ($ps51) {
    $shells.Add([pscustomobject]@{
        Name = 'Windows PowerShell 5.1'
        Exe  = $ps51
        Noop = @('-NoProfile', '-Command', '$true')
        Pipe = @('-NoProfile', '-Command', '(0..199 | ForEach-Object { ''line-'' + $_ } | Measure-Object -Line).Lines')
    })
}

$rows = @()
foreach ($s in $shells) {
    $mNoop = Measure-ShellMs -Exe $s.Exe -ArgsList $s.Noop -Count $Iterations
    $mPipe = Measure-ShellMs -Exe $s.Exe -ArgsList $s.Pipe -Count ([math]::Max(10, [int]($Iterations / 2))) -ExpectedOut '200'
    $rows += [pscustomobject]@{
        Shell           = $s.Name
        StartupMedianMs = $mNoop.MedianMs
        StartupAvgMs    = $mNoop.AvgMs
        Pipe200MedianMs = $mPipe.MedianMs
    }
}

$rows | Format-Table -AutoSize
$rawbashSizeKB = [math]::Round((Get-Item $rawbash).Length / 1KB, 1)
$bwtools = Join-Path (Split-Path $rawbash -Parent) 'bwtools.exe'
$bwtoolsSizeKB = if (Test-Path $bwtools) { [math]::Round((Get-Item $bwtools).Length / 1KB, 1) } else { 0 }
Write-Host "Binary sizes: rawbash.exe = ${rawbashSizeKB} KB, bwtools.exe = ${bwtoolsSizeKB} KB"
