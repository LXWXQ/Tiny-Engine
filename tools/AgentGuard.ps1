# AgentGuard.ps1 - verify one worker track stayed inside its task allowlist.
# Exit 0 = PASS, 1 = violation or setup error. ASCII only (PowerShell 5.1 safe).

[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string[]]$Allow,

    [string]$Base = "main",

    [string]$Ownership = "",

    [switch]$IncludeUncommitted,

    [switch]$Quiet
)

$ErrorActionPreference = "Stop"

function Fail([string]$Message) {
    Write-Host "[guard] FAIL $Message" -ForegroundColor Red
    exit 1
}

function ConvertTo-PathRegex([string]$Glob) {
    $g = $Glob.Replace('\', '/').Trim()
    $sb = New-Object System.Text.StringBuilder
    [void]$sb.Append('^')
    $i = 0
    while ($i -lt $g.Length) {
        $c = $g[$i]
        if ($c -eq '*') {
            if (($i + 1) -lt $g.Length -and $g[$i + 1] -eq '*') {
                $i += 2
                if ($i -lt $g.Length -and $g[$i] -eq '/') { $i++ }
                [void]$sb.Append('.*')
                continue
            }
            [void]$sb.Append('[^/]*')
            $i++
            continue
        }
        if ($c -eq '?') {
            [void]$sb.Append('[^/]')
            $i++
            continue
        }
        [void]$sb.Append([Regex]::Escape([string]$c))
        $i++
    }
    [void]$sb.Append('$')
    return $sb.ToString()
}

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
Push-Location $repoRoot
try {
    if (-not $Ownership) { $Ownership = Join-Path $PSScriptRoot "agent-ownership.json" }
    if (-not (Test-Path -LiteralPath $Ownership)) { Fail "ownership file not found: $Ownership" }

    $cfg = Get-Content -Raw -LiteralPath $Ownership | ConvertFrom-Json
    $locked = @($cfg.locked)
    $exceptions = @()
    if ($cfg.PSObject.Properties.Name -contains "exceptions") { $exceptions = @($cfg.exceptions | Where-Object { $_ }) }

    $allowPatterns = @()
    foreach ($a in $Allow) {
        $allowPatterns += @($a -split ',' | ForEach-Object { $_.Trim() } | Where-Object { $_ })
    }
    if ($allowPatterns.Count -eq 0) { Fail "empty -Allow list" }

    & git rev-parse --verify --quiet $Base | Out-Null
    if ($LASTEXITCODE -ne 0) { Fail "base ref not found: $Base" }

    $changed = New-Object System.Collections.Generic.List[string]
    $diff = & git -c core.quotepath=false diff --name-only "$Base...HEAD"
    if ($LASTEXITCODE -ne 0) { Fail "git diff failed against $Base" }
    foreach ($line in @($diff)) {
        if ($line) { $changed.Add($line.Trim()) }
    }

    if ($IncludeUncommitted) {
        $status = & git -c core.quotepath=false status --porcelain
        if ($LASTEXITCODE -ne 0) { Fail "git status failed" }
        foreach ($line in @($status)) {
            if (-not $line -or $line.Length -lt 4) { continue }
            $p = $line.Substring(3).Trim()
            if ($p -match ' -> ') { $p = ($p -split ' -> ')[-1] }
            $changed.Add($p.Trim('"'))
        }
    }

    $files = @($changed | Sort-Object -Unique)
    $lockedRx = @($locked | ForEach-Object { ConvertTo-PathRegex $_ })
    $allowRx = @($allowPatterns | ForEach-Object { ConvertTo-PathRegex $_ })
    $exceptionRx = @($exceptions | ForEach-Object { ConvertTo-PathRegex $_ })

    $violations = New-Object System.Collections.Generic.List[string]
    foreach ($f in $files) {
        $norm = $f.Replace('\', '/')
        $hitLocked = $false
        foreach ($rx in $lockedRx) {
            if ($norm -match $rx) { $hitLocked = $true; break }
        }
        if ($hitLocked) {
            $exempt = $false
            foreach ($rx in $exceptionRx) { if ($norm -match $rx) { $exempt = $true; break } }
            if (-not $exempt) { $violations.Add("LOCKED  $norm"); continue }
        }

        $allowed = $false
        foreach ($rx in $allowRx) {
            if ($norm -match $rx) { $allowed = $true; break }
        }
        if (-not $allowed) { $violations.Add("OUTSIDE $norm") }
    }

    if ($violations.Count -gt 0) {
        Write-Host "[guard] FAIL $($violations.Count) violation(s) vs $Base" -ForegroundColor Red
        $violations | ForEach-Object { Write-Host "  $_" }
        Write-Host "[guard] allow: $($allowPatterns -join ', ')"
        exit 1
    }

    Write-Host "[guard] PASS $($files.Count) changed file(s) vs $Base" -ForegroundColor Green
    if ($exceptions.Count -gt 0) { Write-Host "[guard] exceptions: $($exceptions -join ', ')" }
    if (-not $Quiet) { $files | ForEach-Object { Write-Host "  $_" } }
    exit 0
}
finally {
    Pop-Location
}