# AgentWorktree.ps1 - create/list/remove worker worktrees next to the repo.
# A worktree shares one .git, so no repository copy is needed. ASCII only.

[CmdletBinding()]
param(
    [ValidateSet("New", "List", "Remove")]
    [string]$Action = "List",

    [string]$Name = "",

    [string]$Branch = "",

    [string]$Base = "main",

    [switch]$Force,

    [switch]$DeleteBranch
)

$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$parent = Split-Path -Parent $repoRoot

function Fail([string]$Message) {
    Write-Host "[worktree] FAIL $Message" -ForegroundColor Red
    exit 1
}

& git -C $repoRoot rev-parse --is-inside-work-tree | Out-Null
if ($LASTEXITCODE -ne 0) { Fail "not a git repo: $repoRoot" }

if ($Action -eq "List") {
    & git -C $repoRoot worktree list
    exit $LASTEXITCODE
}

if (-not $Name) { Fail "-Name is required for $Action" }
if ($Name -notmatch '^[a-z0-9][a-z0-9-]*$') {
    Fail "-Name must be lowercase letters/digits/hyphen: $Name"
}

$path = Join-Path $parent ("tiny-" + $Name)
if (-not $Branch) { $Branch = "wt/" + $Name }

if ($Action -eq "New") {
    if (Test-Path -LiteralPath $path) { Fail "path already exists: $path" }

    & git -C $repoRoot rev-parse --verify --quiet $Base | Out-Null
    if ($LASTEXITCODE -ne 0) { Fail "base ref not found: $Base" }

    & git -C $repoRoot worktree add $path -b $Branch $Base
    if ($LASTEXITCODE -ne 0) { Fail "git worktree add failed" }

    $depTarget = Join-Path $repoRoot "3rdParty"
    $depLink = Join-Path $path "3rdParty"
    if (Test-Path -LiteralPath $depTarget) {
        if (-not (Test-Path -LiteralPath $depLink)) {
            New-Item -ItemType Junction -Path $depLink -Target $depTarget | Out-Null
            Write-Host "[worktree] junction 3rdParty -> $depTarget"
        }
    } else {
        Write-Host "[worktree] WARN $depTarget missing; run tools\SetupDependencies.ps1 in the worktree"
    }

    Write-Host "[worktree] created $path (branch $Branch from $Base)" -ForegroundColor Green
    Write-Host "[worktree] build: tools\build.ps1 -BuildDir build-wt-$Name -Config Debug"
    Write-Host "[worktree] test:  tools\Validate.ps1 -Only <case> -NoBuild -BuildDir build-wt-$Name -Config Debug"
    exit 0
}

if ($Action -eq "Remove") {
    if (-not (Test-Path -LiteralPath $path)) { Fail "path not found: $path" }

    $gitArgs = @("-C", $repoRoot, "worktree", "remove")
    if ($Force) { $gitArgs += "--force" }
    $gitArgs += $path
    & git @gitArgs
    if ($LASTEXITCODE -ne 0) { Fail "git worktree remove failed (use -Force when dirty)" }

    if ($DeleteBranch) {
        & git -C $repoRoot branch -D $Branch
        if ($LASTEXITCODE -ne 0) { Fail "branch delete failed (still checked out?): $Branch" }
        Write-Host "[worktree] deleted branch $Branch"
    }

    Write-Host "[worktree] removed $path" -ForegroundColor Green
    exit 0
}