[CmdletBinding()]

param(

    [switch]$All,

    [switch]$ListRules,

    [string[]]$AllowProbePaths = @(),

    [switch]$SkipProbeResidue,

    [switch]$SkipMixedEol,

    [switch]$SkipBomDrift

)

# Repository guards: the cheap, deterministic checks that do not need a GPU.

# Every rule below exists because a real bug slipped past the expensive checks:

# probe code left in a claimed-final build, and files whose byte-level encoding

# changed under a patch script (which silently breaks later byte-exact edits).

$ErrorActionPreference = "Stop"

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path

Set-Location $repoRoot

$scanRoots = @("src", "shaders", "tools")

$scanExtensions = @(".cpp", ".h", ".hpp", ".frag", ".vert", ".comp", ".ps1", ".py", ".json")

# Temporary probe markers. Decision 127 (cheap fragment), 144 (no-skybox),

# 141 (velocity sentinel) all lived in the tree for a while; the rule is that a

# measurement probe must never survive the measurement.

$probeMarkers = @(

    @{ Marker = "TEMPCHEAPFRAG"; Rule = "decision 127 cheap-fragment probe" },

    @{ Marker = "TEMPNOSKYBOX"; Rule = "decision 144 no-skybox probe" },

    @{ Marker = "TEMPSENTINEL"; Rule = "decision 141 velocity sentinel probe" },

    @{ Marker = "TEMPDEBUG"; Rule = "temporary debug output" }

)

if ($ListRules) {

    Write-Host "[guards] probe residue markers:"

    foreach ($m in $probeMarkers) { Write-Host ("  {0,-14} {1}" -f $m.Marker, $m.Rule) }

    Write-Host "[guards] mixed line endings: a file must not mix CRLF and lone LF"

    Write-Host "[guards] BOM drift: a changed file must not add or drop a UTF-8 BOM"

    Write-Host ("[guards] scanned roots: {0}" -f ($scanRoots -join ", "))

    exit 0

}

function Invoke-GitList {
    param([string[]]$Arguments)

    # Git prints CRLF normalisation warnings to stderr. Under
    # $ErrorActionPreference = Stop each one becomes a terminating
    # NativeCommandError, which would abort the guard run. Merge and filter.
    $previous = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $raw = @(& git -C $repoRoot @Arguments 2>&1)
    } finally {
        $ErrorActionPreference = $previous
    }
    $result = @()
    foreach ($line in $raw) {
        if ($line -isnot [string]) { continue }
        if ($line.StartsWith("warning:")) { continue }
        if ([string]::IsNullOrWhiteSpace($line)) { continue }
        $result += $line.Trim()
    }
    return $result
}

function Get-ScannedFiles {

    param([switch]$OnlyChanged)

    $files = @()

    foreach ($root in $scanRoots) {

        $full = Join-Path $repoRoot $root

        if (-not (Test-Path -LiteralPath $full)) { continue }

        $files += Get-ChildItem -LiteralPath $full -Recurse -File | Where-Object { $scanExtensions -contains $_.Extension }

    }

    $rootFiles = @("main.cpp", "CMakeLists.txt")

    foreach ($name in $rootFiles) {

        $full = Join-Path $repoRoot $name

        if (Test-Path -LiteralPath $full) { $files += Get-Item -LiteralPath $full }

    }

    if ($OnlyChanged) {

        $changed = Invoke-GitList @("diff", "--name-only", "HEAD")

        $untracked = Invoke-GitList @("ls-files", "--others", "--exclude-standard")

        $set = @{}

        foreach ($line in ($changed + $untracked)) {

            if ([string]::IsNullOrWhiteSpace($line)) { continue }

            $set[$line.Trim().Replace("/", "\")] = $true

        }

        $files = @($files | Where-Object {

            $rel = $_.FullName.Substring($repoRoot.Length).TrimStart("\", "/")

            $set.ContainsKey($rel)

        })

    }

    return $files

}

$failures = [System.Collections.Generic.List[string]]::new()

$checked = 0

# Rule 1: probe residue.

if (-not $SkipProbeResidue) {

    $files = Get-ScannedFiles -OnlyChanged:(-not $All)

    foreach ($file in $files) {

        $rel = $file.FullName.Substring($repoRoot.Length).TrimStart("\", "/")

        # This script owns the marker table, so it always mentions every marker.
        if ($rel -eq "tools\RepoGuards.ps1") { continue }
        if ($AllowProbePaths -contains $rel) { continue }

        foreach ($m in $probeMarkers) {

            $hit = Select-String -LiteralPath $file.FullName -Pattern $m.Marker -SimpleMatch -ErrorAction SilentlyContinue |

                Select-Object -First 1

            if ($null -ne $hit) {

                $failures.Add(("probe residue {0}:{1} ({2}: {3})" -f $rel, $hit.LineNumber, $m.Marker, $m.Rule))

            }

        }

        $checked++

    }

    Write-Host ("[guards] probe residue | files={0}" -f $files.Count)

}

# Rule 2: mixed line endings (a patch script that writes text with a different

# newline convention than the file had corrupts every later byte-exact edit).

if (-not $SkipMixedEol) {

    $files = Get-ScannedFiles -OnlyChanged:(-not $All)

    foreach ($file in $files) {

        $rel = $file.FullName.Substring($repoRoot.Length).TrimStart("\", "/")

        $raw = [System.IO.File]::ReadAllText($file.FullName)

        $crlf = ([regex]::Matches($raw, "\r\n")).Count

        $lf = ([regex]::Matches($raw, "\n")).Count - $crlf

        $cr = ([regex]::Matches($raw, "\r")).Count - $crlf

        if ($crlf -gt 0 -and ($lf -gt 0 -or $cr -gt 0)) {

            $failures.Add(("mixed line endings {0} (crlf={1} lf={2} cr={3})" -f $rel, $crlf, $lf, $cr))

        }

    }

    Write-Host ("[guards] mixed line endings | files={0}" -f $files.Count)

}

# Rule 3: BOM drift against HEAD. Byte-level BOM changes are invisible in review

# and break scripts that decode with a strict codec.

if (-not $SkipBomDrift) {

    $tracked = @(Invoke-GitList @("diff", "--name-only", "HEAD") |
        Where-Object { $scanExtensions -contains [System.IO.Path]::GetExtension($_) })

    $temp = Join-Path ([System.IO.Path]::GetTempPath()) ("bomcheck-" + [Guid]::NewGuid().ToString("N") + ".bin")

    foreach ($rel in $tracked) {

        $full = Join-Path $repoRoot $rel.Replace("/", "\")

        if (-not (Test-Path -LiteralPath $full)) { continue }

        $now = [System.IO.File]::ReadAllBytes($full)

        $nowBom = ($now.Length -ge 3 -and $now[0] -eq 0xEF -and $now[1] -eq 0xBB -and $now[2] -eq 0xBF)

        # TD#33 回归：只看 UTF-8 BOM 抓不到「整份文件被转成 UTF-16」——
        # tools/Golden.ps1 原本是 UTF-16 LE，被转成 UTF-8 后 BOM 守卫放行，
        # 但 PS 5.1 按 ANSI 读中文注释会直接语法错（8 处 ParseError）。
        $nowUtf16 = ($now.Length -ge 2 -and (($now[0] -eq 0xFF -and $now[1] -eq 0xFE) -or ($now[0] -eq 0xFE -and $now[1] -eq 0xFF)))

        if (Test-Path -LiteralPath $temp) { Remove-Item -LiteralPath $temp -Force }

        & cmd /c ("git -C ""{0}"" show ""HEAD:{1}"" > ""{2}"" 2>nul" -f $repoRoot, $rel, $temp)

        if (-not (Test-Path -LiteralPath $temp)) { continue }

        $head = [System.IO.File]::ReadAllBytes($temp)

        $headBom = ($head.Length -ge 3 -and $head[0] -eq 0xEF -and $head[1] -eq 0xBB -and $head[2] -eq 0xBF)

        $headUtf16 = ($head.Length -ge 2 -and (($head[0] -eq 0xFF -and $head[1] -eq 0xFE) -or ($head[0] -eq 0xFE -and $head[1] -eq 0xFF)))

        if ($nowBom -ne $headBom) {

            $failures.Add(("BOM drift {0} (head={1} now={2})" -f $rel, $headBom, $nowBom))

        }

        if ($nowUtf16 -ne $headUtf16) {

            $failures.Add(("encoding drift {0} (headUtf16={1} nowUtf16={2})" -f $rel, $headUtf16, $nowUtf16))

        }

    }

    if (Test-Path -LiteralPath $temp) { Remove-Item -LiteralPath $temp -Force }

    Write-Host ("[guards] BOM drift | files={0}" -f $tracked.Count)

}

if ($failures.Count -gt 0) {

    foreach ($f in $failures) { Write-Host ("[guards] FAIL " + $f) }

    Write-Host ("[guards] FAIL | failures={0}" -f $failures.Count)

    exit 1

}

Write-Host ("[guards] PASS | files={0}" -f $checked)

exit 0

