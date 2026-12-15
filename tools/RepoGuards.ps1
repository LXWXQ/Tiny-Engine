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
    Write-Host "[guards] doc numbers: numeric claims in docs/README.md and docs/20-pipeline/shaders.md must match the tree"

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

# Rule 4: numeric claims in the architecture docs must match the tree. The docs
# are the only context a fresh LLM session gets, so a stale count is a lie that
# propagates into every later estimate (shader count, source size, decision count).
#
# Patterns are built with [regex]::Unescape so this file stays ASCII-only: PS 5.1
# reads a BOM-less .ps1 as ANSI, and a literal CJK regex would never match there.

if (-not $SkipDocNumbers) {

    # CJK code points are spelled out as [char] literals so this file stays ASCII.
    $cGe = [char]0x4E2A; $cYuan = [char]0x6E90; $cWen = [char]0x6587; $cJian = [char]0x4EF6; $cJianKey = [char]0x952E
    $cYue = [char]0x7EA6; $cWan = [char]0x4E07; $cHang = [char]0x884C; $cDe = [char]0x7684
    $cTiao = [char]0x6761; $cGuan = [char]0x5173; $cShe = [char]0x8BBE; $cJi = [char]0x8BA1
    $cJue = [char]0x51B3; $cCe = [char]0x7B56; $cQing = [char]0x6E05; $cDan = [char]0x5355
    $cOpen = [char]0xFF08; $cClose = [char]0xFF09

    $patSource = '(\d+)\s*' + $cGe + $cYuan + $cWen + $cJian

    $patWan = $cYue + '\s*([\d\.]+)\s*' + $cWan + $cHang

    $patRenderGraph = '(\d+)\s*' + $cHang + $cDe + '\s*`?RenderGraph\.cpp'

    $patShader = '(\d+)\s*' + $cGe + '\s*shader'

    $patDecisions = '(\d+)\s*' + $cTiao + $cGuan + $cJianKey + $cShe + $cJi + $cJue + $cCe

    $patListHead = $cQing + $cDan + $cOpen + '(\d+)\s*' + $cGe + $cWen + $cJian + $cClose

    $patDecisionHeading = '^## ' + $cJue + $cCe + '\s*\d+'

    $shaderDir = Join-Path $repoRoot "shaders"

    $shaderNames = @(Get-ChildItem -LiteralPath $shaderDir -File |

        Where-Object { $_.Extension -in ".vert", ".frag", ".comp" } |

        ForEach-Object Name | Sort-Object -Unique)

    $shaderCount = $shaderNames.Count

    $sourceFiles = @(Get-ChildItem -LiteralPath (Join-Path $repoRoot "src") -Recurse -File |

        Where-Object { $_.Extension -in ".h", ".cpp" })

    $sourceCount = $sourceFiles.Count

    $sourceLines = 0

    foreach ($f in $sourceFiles) { $sourceLines += @(Get-Content -LiteralPath $f.FullName -Encoding UTF8).Count }

    $sourceWan = [Math]::Round($sourceLines / 10000.0, 2)

    $renderGraphLines = @(Get-Content -LiteralPath (Join-Path $repoRoot "src\RHI\RenderGraph.cpp") -Encoding UTF8).Count

    $decisionCount = @(Get-Content -LiteralPath (Join-Path $repoRoot "docs\10-architecture\decisions.md") -Encoding UTF8 |

        Where-Object { $_ -match $patDecisionHeading }).Count

    $readme = [System.IO.File]::ReadAllText((Join-Path $repoRoot "docs\README.md"), [System.Text.Encoding]::UTF8)

    function Add-DocNumberFailure([string]$Where, [string]$Claim, [string]$Actual) {

        $script:failures.Add(("doc number {0}: doc says '{1}', tree says '{2}'" -f $Where, $Claim, $Actual))

    }

    $m = [regex]::Match($readme, $patSource)

    if (-not $m.Success) { Add-DocNumberFailure "docs/README.md" "no source-file count claim" ("sourceFiles=" + $sourceCount) }

    elseif ([int]$m.Groups[1].Value -ne $sourceCount) { Add-DocNumberFailure "docs/README.md" ($m.Groups[1].Value + " source files") ("sourceFiles=" + $sourceCount) }

    $m = [regex]::Match($readme, $patWan)

    if (-not $m.Success) { Add-DocNumberFailure "docs/README.md" "no 'about N wan lines' claim" ("sourceLines=" + $sourceLines) }

    elseif ([Math]::Abs([double]$m.Groups[1].Value - $sourceWan) -gt 0.1) { Add-DocNumberFailure "docs/README.md" ($m.Groups[1].Value + " wan lines") ("sourceLines=" + $sourceLines + " (" + $sourceWan + " wan)") }

    $m = [regex]::Match($readme, $patRenderGraph)

    if (-not $m.Success) { Add-DocNumberFailure "docs/README.md" "no RenderGraph.cpp line-count claim" ("lines=" + $renderGraphLines) }

    elseif ([int]$m.Groups[1].Value -ne $renderGraphLines) { Add-DocNumberFailure "docs/README.md" ($m.Groups[1].Value + " lines of RenderGraph.cpp") ("lines=" + $renderGraphLines) }

    foreach ($m in [regex]::Matches($readme, $patShader)) {

        if ([int]$m.Groups[1].Value -ne $shaderCount) { Add-DocNumberFailure "docs/README.md" ($m.Groups[1].Value + " shaders") ("shaders=" + $shaderCount) }

    }

    $m = [regex]::Match($readme, $patDecisions)

    if (-not $m.Success) { Add-DocNumberFailure "docs/README.md" "no decision-count claim" ("decisions=" + $decisionCount) }

    elseif ([int]$m.Groups[1].Value -ne $decisionCount) { Add-DocNumberFailure "docs/README.md" ($m.Groups[1].Value + " decisions") ("decisions=" + $decisionCount) }

    $shaderDoc = [System.IO.File]::ReadAllText((Join-Path $repoRoot "docs\20-pipeline\shaders.md"), [System.Text.Encoding]::UTF8)

    $m = [regex]::Match($shaderDoc, $patListHead)

    if (-not $m.Success) { Add-DocNumberFailure "docs/20-pipeline/shaders.md" "no list heading count" ("shaders=" + $shaderCount) }

    elseif ([int]$m.Groups[1].Value -ne $shaderCount) { Add-DocNumberFailure "docs/20-pipeline/shaders.md" ($m.Groups[1].Value + " files") ("shaders=" + $shaderCount) }

    # Every shader source must appear in a table row. Shorthand rows such as
    # `x.vert` / `.frag` carry the stem forward, so a bare `.frag` resolves to the
    # previous file name and the common two-file row still counts both.

    $listed = @{}

    foreach ($line in ($shaderDoc -split "`n")) {

        $stem = $null

        foreach ($hit in [regex]::Matches($line, '`([\w\-]+)?\.(vert|frag|comp)`')) {

            if ($hit.Groups[1].Success) { $stem = $hit.Groups[1].Value }

            if ($stem) { $listed[$stem + "." + $hit.Groups[2].Value] = $true }

        }

    }

    $missing = @($shaderNames | Where-Object { -not $listed.ContainsKey($_) })

    if ($missing.Count -gt 0) {

        $script:failures.Add(("doc number docs/20-pipeline/shaders.md: {0} shader(s) have no table row: {1}" -f $missing.Count, ($missing -join ", ")))

    }

    # Rule 5: claims in docs/10-architecture/*.md must match the tree. Rule 4 covers
    # docs/README.md and shaders.md; this covers the architecture layer: decision-count
    # claims, the numbering boundary between decisions.md and decisions-archive-1.md,
    # decision numbers cited in prose, and the RenderGraph.cpp line claim.

    $cJianKey2 = [char]0x952E; $cQu = [char]0x53D6; $cShe2 = [char]0x820D

    $patArchDecisions = '(\d+)\s*' + $cTiao + $cGuan + $cJianKey2 + '(' + $cShe + $cJi + $cJue + $cCe + '|' + $cQu + $cShe2 + ')'

    $archDir = Join-Path $repoRoot "docs\10-architecture"

    $archFiles = @(Get-ChildItem -LiteralPath $archDir -File | Where-Object { $_.Extension -eq ".md" })

    $decNums = @()

    foreach ($line in [System.IO.File]::ReadAllLines((Join-Path $archDir "decisions.md"), [System.Text.Encoding]::UTF8)) {

        $m = [regex]::Match($line, '^## ' + $cJue + $cCe + '\s*(\d+)')

        if ($m.Success) { $decNums += [int]$m.Groups[1].Value }

    }

    $arcNums = @()

    foreach ($line in [System.IO.File]::ReadAllLines((Join-Path $archDir "decisions-archive-1.md"), [System.Text.Encoding]::UTF8)) {

        $m = [regex]::Match($line, '^## ' + $cJue + $cCe + '\s*(\d+)')

        if ($m.Success) { $arcNums += [int]$m.Groups[1].Value }

    }

    $maxDecision = 0

    if ($decNums.Count -gt 0) { $maxDecision = ($decNums | Measure-Object -Maximum).Maximum }

    if ($decNums.Count -eq 0) {

        $script:failures.Add("arch claim docs/10-architecture/decisions.md: no decision headings found")

    }

    else {

        # Known drift: decisions.md repeats 186/192/193/194/196/197 and has no
        # 169/203/210/211/212. The rule keeps the set from growing; the drift itself
        # is tracked in docs/70-status/known-limits.md.
        $knownDupes = "186,192,193,194,196,197"

        $dupes = @($decNums | Group-Object | Where-Object { $_.Count -gt 1 } | ForEach-Object { [int]$_.Name } | Sort-Object)

        $dupeKey = ($dupes -join ",")

        if ($dupeKey -ne $knownDupes) {

            $script:failures.Add(("arch claim docs/10-architecture/decisions.md: duplicate decision numbers '{0}' (known drift '{1}')" -f $dupeKey, $knownDupes))

        }

    }

    if ($arcNums.Count -eq 0) {

        $script:failures.Add("arch claim docs/10-architecture/decisions-archive-1.md: no decision headings found")

    }

    else {

        if ($arcNums[0] -ne 1 -or $arcNums.Count -ne ($arcNums[-1] - $arcNums[0] + 1)) {

            $script:failures.Add(("arch claim docs/10-architecture/decisions-archive-1.md: {0} headings in {1}..{2} (expected 1..N contiguous)" -f $arcNums.Count, $arcNums[0], $arcNums[-1]))

        }

        if ($decNums.Count -gt 0 -and $decNums[0] -ne ($arcNums[-1] + 1)) {

            $script:failures.Add(("arch claim decision numbering: decisions.md starts at {0}, archive ends at {1}" -f $decNums[0], $arcNums[-1]))

        }

    }

    $archChecked = 0

    foreach ($af in $archFiles) {

        if ($af.Name -eq "decisions-archive-1.md") { continue }

        $archText = [System.IO.File]::ReadAllText($af.FullName, [System.Text.Encoding]::UTF8)

        $archChecked++

        foreach ($m in [regex]::Matches($archText, $patArchDecisions)) {

            if ([int]$m.Groups[1].Value -ne $decisionCount) {

                $script:failures.Add(("arch claim docs/10-architecture/{0}: '{1}' but decisions.md has {2}" -f $af.Name, $m.Value, $decisionCount))

            }

        }

        foreach ($m in [regex]::Matches($archText, $cJue + $cCe + '\s*(\d+)')) {

            $cited = [int]$m.Groups[1].Value

            if ($maxDecision -gt 0 -and ($cited -lt 1 -or $cited -gt $maxDecision)) {

                $script:failures.Add(("arch claim docs/10-architecture/{0}: cites decision {1}, highest is {2}" -f $af.Name, $cited, $maxDecision))

            }

        }

        foreach ($m in [regex]::Matches($archText, 'RenderGraph[^\r\n]{0,24}' + $cYue + '\s*(\d+)\s*' + $cHang)) {

            $claim = [int]$m.Groups[1].Value

            $tol = [Math]::Max(50.0, 0.10 * $renderGraphLines)

            if ([Math]::Abs($claim - $renderGraphLines) -gt $tol) {

                $script:failures.Add(("arch claim docs/10-architecture/{0}: '{1}' but RenderGraph.cpp has {2} lines" -f $af.Name, $m.Value, $renderGraphLines))

            }

        }

    }

    Write-Host ("[guards] arch claims | files={0} maxDecision={1}" -f $archChecked, $maxDecision)
    Write-Host ("[guards] doc numbers | shaders={0} sourceFiles={1} sourceLines={2} renderGraphLines={3} decisions={4}" -f `

        $shaderCount, $sourceCount, $sourceLines, $renderGraphLines, $decisionCount)

}
if ($failures.Count -gt 0) {

    foreach ($f in $failures) { Write-Host ("[guards] FAIL " + $f) }

    Write-Host ("[guards] FAIL | failures={0}" -f $failures.Count)

    exit 1

}

Write-Host ("[guards] PASS | files={0}" -f $checked)

exit 0

