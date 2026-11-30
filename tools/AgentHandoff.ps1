# AgentHandoff.ps1 - produce a handoff report for one worker track.
# Exit 0 only when AgentGuard passes. ASCII only.

[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$Task,

    [Parameter(Mandatory = $true)]
    [string]$Role,

    [Parameter(Mandatory = $true)]
    [string[]]$Allow,

    [string]$Base = "main",

    [string]$OutFile = ""
)

$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
Push-Location $repoRoot
try {
    $guard = Join-Path $PSScriptRoot "AgentGuard.ps1"
    & powershell -NoProfile -ExecutionPolicy Bypass -File $guard -Allow ($Allow -join ',') -Base $Base -IncludeUncommitted
    $guardExit = $LASTEXITCODE

    $branch = (& git rev-parse --abbrev-ref HEAD).Trim()
    $head = (& git rev-parse HEAD).Trim()
    $diffStat = (@(& git diff --stat "$Base...HEAD") -join "`n").Trim()
    $files = @(& git -c core.quotepath=false diff --name-only "$Base...HEAD" | Where-Object { $_ })
    $dirty = @(& git status --porcelain | Where-Object { $_ })

    $validationDirs = @()
    foreach ($d in @(Get-ChildItem -LiteralPath $repoRoot -Directory -Filter "build*" -ErrorAction SilentlyContinue)) {
        $v = Join-Path $d.FullName "validation"
        if (Test-Path -LiteralPath $v) {
            $validationDirs += @(Get-ChildItem -LiteralPath $v -Directory -ErrorAction SilentlyContinue)
        }
    }
    $latestLog = ""
    if ($validationDirs.Count -gt 0) {
        $latestLog = ($validationDirs | Sort-Object LastWriteTime -Descending | Select-Object -First 1).FullName
    }

    if (-not $OutFile) {
        $slug = ($Task -replace '[^A-Za-z0-9._-]', '-')
        $OutFile = Join-Path $repoRoot ("build\handoffs\handoff-" + $slug + ".md")
    }
    $outDir = Split-Path -Parent $OutFile
    if ($outDir) { New-Item -ItemType Directory -Force -Path $outDir | Out-Null }

    $lines = New-Object System.Collections.Generic.List[string]
    $lines.Add("# Handoff: $Task")
    $lines.Add("")
    $lines.Add("- role: $Role")
    $lines.Add("- branch: $branch")
    $lines.Add("- head: $head")
    $lines.Add("- base: $Base")
    $lines.Add("- guard: $(if ($guardExit -eq 0) { 'PASS' } else { 'FAIL' })")
    $lines.Add("- uncommitted: $($dirty.Count)")
    $lines.Add("- latest validation logs: $(if ($latestLog) { $latestLog } else { '(none)' })")
    $lines.Add("")
    $lines.Add("## Changed files")
    if ($files.Count -eq 0) { $lines.Add("- (none)") }
    foreach ($f in $files) { $lines.Add("- $f") }
    $lines.Add("")
    $lines.Add("## Diff stat")
    $lines.Add('```')
    if ($diffStat) { $lines.Add($diffStat) } else { $lines.Add("(no commits ahead of $Base)") }
    $lines.Add('```')
    $lines.Add("")
    $lines.Add("## Reviewer checklist")
    $lines.Add("- guard PASS and changed files match the task packet ALLOW list")
    $lines.Add("- L1 command and its exact PASS/FAIL line are attached")
    $lines.Add("- no opportunistic refactor, no docs edit, no build artifacts")
    $lines.Add("- integration steps (flags, pass order, config) are listed in the packet")

    [IO.File]::WriteAllText($OutFile, (($lines -join "`r`n") + "`r`n"), (New-Object Text.UTF8Encoding($false)))
    Write-Host "[handoff] wrote $OutFile" -ForegroundColor Green
    Get-Content -LiteralPath $OutFile | ForEach-Object { Write-Host $_ }
    exit $guardExit
}
finally {
    Pop-Location
}