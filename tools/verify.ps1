# The verification gate. A change is not done, and is not committed, until
# it passes every check here:
#   1. build: the dev build (/W4 /WX: any compiler warning fails it). It
#      compiles everything, the live test control too; the debug and
#      release builds are CI's, on every pull request.
#   2. clang-tidy on the changed C++ files (several at once): any finding
#      on a changed line fails
#   3. cppcheck on the same files: same rule; a file it cannot analyse fails
#   4. qmllint on the changed QML files: any finding on a changed line fails
#   5. the test functions changed with the code (a test written for this
#      fix, and the tests calling a changed helper; a change elsewhere in a
#      test file, as its fixture, runs all of that file), plus the quick
#      source scans, in the dev build (Release). The gate is about the code
#      itself: security, memory (clang-analyzer, cppcheck), bad and slow
#      code (bugprone, cert, performance); every test runs in CI. -Full runs
#      every test, the heavy sound tests included (the release candidate).
# Findings on lines that were not changed are old ones: listed in the log,
# never hidden, but they do not fail the gate. It is meant to take minutes,
# not hours: the time each step took is in the summary.
# Full output: build\verify\verify.log. Verdict: build\verify\last.json.
param([switch]$Force, [switch]$Full)
$ErrorActionPreference = 'Continue'
Set-Location (Split-Path $PSScriptRoot -Parent)
$root = (Get-Location).Path
[Environment]::CurrentDirectory = $root
$outDir = Join-Path $root 'build\verify'
New-Item -ItemType Directory -Force $outDir | Out-Null
$log = Join-Path $outDir 'verify.log'
$resultFile = Join-Path $outDir 'last.json'

function Write-Log([string]$text) { Add-Content -Path $log -Value $text -Encoding utf8 }

# ------------------------------------------------------------ what changed
$head = (git rev-parse HEAD | Out-String).Trim()
$untracked = @(git ls-files --others --exclude-standard | Where-Object { $_ })
$changed = @(@(git diff --name-only HEAD) + $untracked | Where-Object { $_ -and (Test-Path $_ -PathType Leaf) } |
    Sort-Object -Unique)
$sources = @($changed | Where-Object { $_ -match '^(src|tests|cmake|tools|ports)/|CMakeLists\.txt$|CMakePresets\.json$|vcpkg\.json$' })

# Which tests: the ones changed with the code (-Full: all of them).
$allTests = [bool]$Full
$testNames = New-Object 'System.Collections.Generic.HashSet[string]'
$testFiles = @{}
foreach ($file in $sources) {
    if ($file -match '^tests/[^/]+/(tst_\w+)\.cpp$') { [void]$testNames.Add($Matches[1]); $testFiles[$Matches[1]] = $file }
}
# (The source scans, named without tst_, are quick and always run.)
$testFilter = if ($allTests) { '' } else { '^([^t]|t[^s]|ts[^t]|tst[^_])' + $(if ($testNames.Count) { '|^(' + (@($testNames | Sort-Object) -join '|') + ')$' } else { '' }) }

$sha = [System.Security.Cryptography.SHA256]::Create()
$material = New-Object System.Text.StringBuilder
[void]$material.AppendLine($head)
[void]$material.AppendLine("full=$allTests") # (a passed subset never answers for -Full)
[void]$material.AppendLine((git diff HEAD | Out-String))
foreach ($file in $untracked) {
    if (Test-Path $file -PathType Leaf) {
        [void]$material.AppendLine($file)
        [void]$material.AppendLine([Convert]::ToBase64String($sha.ComputeHash([IO.File]::ReadAllBytes((Join-Path $root $file)))))
    }
}
$fingerprint = [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($material.ToString()))).Replace('-', '')

if (-not $Force -and (Test-Path $resultFile)) {
    $last = Get-Content $resultFile -Raw | ConvertFrom-Json
    if ($last.fingerprint -eq $fingerprint) {
        Write-Output $last.summary
        if ($last.passed) { exit 0 } else { exit 1 }
    }
}

Set-Content -Path $log -Value "verify $(Get-Date -Format s) at $head" -Encoding utf8
Write-Log "changed files:`n  $($changed -join "`n  ")"

$checks = New-Object System.Collections.ArrayList
$clock = [Diagnostics.Stopwatch]::StartNew()
$script:lastCheckAt = 0.0
function Add-Check([string]$name, [bool]$passed, [string]$detail) {
    $now = $clock.Elapsed.TotalSeconds
    $name = '{0} ({1:N0} s)' -f $name, ($now - $script:lastCheckAt) # (the time since the check before)
    $script:lastCheckAt = $now
    [void]$checks.Add([pscustomobject]@{ name = $name; passed = $passed; detail = $detail })
    Write-Log ("== {0}: {1} {2}" -f $name, $(if ($passed) { 'PASS' } else { 'FAIL' }), $detail)
}

function Save-Result([bool]$nothingToCheck) {
    $passed = @($checks | Where-Object { -not $_.passed }).Count -eq 0
    $lines = foreach ($c in $checks) { '[{0}] {1}: {2}' -f $(if ($c.passed) { 'PASS' } else { 'FAIL' }), $c.name, $c.detail }
    $took = $clock.Elapsed
    $summary = ('Verification gate {0} in {1}m {2:D2}s' -f $(if ($passed) { 'PASSED' } else { 'FAILED' }), [int][Math]::Floor($took.TotalMinutes), $took.Seconds) +
        "`n" + ($lines -join "`n") +
        "`nFull log: build\verify\verify.log"
    [pscustomobject]@{
        fingerprint = $fingerprint; passed = $passed; nothingToCheck = $nothingToCheck
        summary = $summary; time = (Get-Date -Format s)
    } | ConvertTo-Json | Set-Content -Path $resultFile -Encoding utf8
    Write-Log $summary
    Write-Output $summary
    if ($passed) { exit 0 } else { exit 1 }
}

# (-Full always builds and runs every test: the release candidate is a clean
# checkout of the release commit, with nothing uncommitted, and it once
# passed here without building or testing anything.)
if ($sources.Count -eq 0 -and -not $Full) {
    Add-Check 'changes' $true 'no source changes to check'
    Save-Result $true
}

# Lines added or changed against HEAD, per file ('ALL' for a new file).
$changedLines = @{}
$deletedAt = @{} # (lines only taken out: the line they were after, to know the test function they were in)
foreach ($file in $changed) {
    if ($untracked -contains $file) { $changedLines[$file] = 'ALL'; continue }
    $set = New-Object 'System.Collections.Generic.HashSet[int]'
    $gone = New-Object 'System.Collections.Generic.HashSet[int]'
    foreach ($line in (git diff -U0 HEAD -- $file)) {
        if ($line -match '^@@ -\d+(?:,\d+)? \+(\d+)(?:,(\d+))? @@') {
            $start = [int]$Matches[1]
            $count = if ($Matches[2]) { [int]$Matches[2] } else { 1 }
            for ($i = $start; $i -lt $start + $count; $i++) { [void]$set.Add($i) }
            if ($count -eq 0) { [void]$gone.Add([Math]::Max(1, $start)) }
        }
    }
    $changedLines[$file] = $set
    $deletedAt[$file] = $gone
}

function ConvertTo-Relative([string]$path) {
    if ([string]::IsNullOrWhiteSpace($path)) { throw 'no file name' }
    $full = [IO.Path]::GetFullPath($path)
    if (-not $full.StartsWith($root, [StringComparison]::OrdinalIgnoreCase)) { return $null }
    return $full.Substring($root.Length).TrimStart('\', '/').Replace('\', '/')
}

function Test-ChangedLine([string]$path, [int]$line) {
    # A finding that cannot be placed is never waved through as an old one.
    try { $rel = ConvertTo-Relative $path } catch { Write-Log "cannot place a finding in '$path': $_"; return $true }
    if ($null -eq $rel -or -not $changedLines.ContainsKey($rel)) { return $false }
    $lines = $changedLines[$rel]
    return ($lines -eq 'ALL') -or $lines.Contains($line)
}

# ------------------------------------------------------------ environment
if (-not $env:VCPKG_ROOT) { $env:VCPKG_ROOT = Join-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) 'vcpkg' } # (next to the project)
if (-not $env:QT_ROOT_DIR) { $env:QT_ROOT_DIR = 'C:\Qt\6.10.2\msvc2022_64' }
$vsInstaller = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer"
$vs = & "$vsInstaller\vswhere.exe" -latest -products * -property installationPath
if (-not $env:VSCMD_VER) {
    $env:PATH = "$vsInstaller;$env:PATH" # the dev shell looks for vswhere on PATH
    & "$vs\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
    Set-Location $root
}

function Invoke-Logged([string]$name, [string]$exe, [string[]]$arguments) {
    $file = Join-Path $outDir "$name.log"
    & $exe @arguments *>&1 | ForEach-Object { "$_" } | Out-File -FilePath $file -Encoding utf8
    $code = $LASTEXITCODE
    Write-Log "---- $name ($exe $($arguments -join ' ')) exit $code"
    Get-Content $file | Add-Content -Path $log -Encoding utf8
    return [pscustomobject]@{ Code = $code; File = $file }
}

function Get-Tail([string]$file, [int]$count) { (Get-Content $file -Tail $count) -join "`n" }

# ------------------------------------------------------------ 1. build
# One build: the dev build (Release, the live test control in it too:
# docs/testing/live-test-control.md), what the tests run in. Two builds of
# the same code doubled the wait for nothing CI's debug build would miss.
# What runs from build\dev (the app, a test) locks files this build writes.
# Only that folder: a soak, sanitizer or other run elsewhere in build\ is
# left alone (stopping it looked like a crash: exit -1, no report).
Get-Process | Where-Object { $_.Path -and $_.Path.StartsWith((Join-Path $root 'build\dev\'), [StringComparison]::OrdinalIgnoreCase) } |
    Stop-Process -Force
# (Configured every time: the preset's values may have changed, and a
# build alone keeps the old ones.)
$devConfigure = Invoke-Logged 'configure-dev' 'cmake' @('--preset', 'dev')
$devConfigured = $devConfigure.Code -eq 0
if (-not $devConfigured) { Add-Check 'build (/W4 /WX)' $false ("cmake --preset dev failed:`n" + (Get-Tail $devConfigure.File 15)) }
$devBuilt = $false
if ($devConfigured) {
    $devBuild = Invoke-Logged 'build-dev' 'cmake' @('--build', '--preset', 'dev')
    $devBuilt = $devBuild.Code -eq 0
    if ($devBuilt) { Add-Check 'build (/W4 /WX)' $true 'the dev build: no errors, no warnings' }
    else {
        $errors = @(Get-Content $devBuild.File | Where-Object { $_ -match ': (fatal )?error |: warning C\d+|error LNK' } | Select-Object -First 20)
        Add-Check 'build (/W4 /WX)' $false ("build failed:`n" + $(if ($errors) { $errors -join "`n" } else { Get-Tail $devBuild.File 20 }))
    }
}

# ------------------------------------------------------------ 2-3. C++ lint
# The changed C++ files a build compiles (its compile database), less `skip`.
function Get-CompiledFiles([string]$buildDir, $skip) {
    $db = Join-Path $root "$buildDir\compile_commands.json"
    $compiled = if (Test-Path $db) { Get-Content $db -Raw } else { '' }
    $files = New-Object System.Collections.Generic.List[string]
    foreach ($file in $sources) {
        $candidates = @()
        if ($file -match '\.cpp$') { $candidates = @($file) }
        elseif ($file -match '\.h$') { $candidates = @(($file -replace '\.h$', '.cpp')) }
        foreach ($c in $candidates) {
            if ((Test-Path $c) -and $compiled.Contains((Join-Path $root $c).Replace('\', '/')) -and -not $files.Contains($c) -and -not $skip.Contains($c)) {
                $files.Add($c)
            }
        }
    }
    return , $files
}
$finding = '^(?<file>(?:[A-Za-z]:)?[^:]+):(?<line>\d+):(?<col>\d+): (?<sev>[a-z]+): (?<msg>.*)$'

# clang-tidy on `cppFiles` with `buildDir`'s compile database, in the
# background: one clang-tidy per file, several at once, the largest file
# first (one after another, then the tests after them, took most of the
# gate's time; the largest alone takes minutes, so it starts first and the
# QML lint and the tests run meanwhile). $null when there is nothing to check.
function Start-ClangTidy([string]$buildDir, $cppFiles) {
    if ($cppFiles.Count -eq 0) { return $null }
    $tidyDir = Join-Path $outDir 'clang-tidy'
    New-Item -ItemType Directory -Force $tidyDir | Out-Null
    $atOnce = [Math]::Max(1, [Math]::Min(5, [Environment]::ProcessorCount / 2)) # (each takes ~1-2 GB; cores left for the tests)
    $largestFirst = @($cppFiles | Sort-Object { (Get-Item (Join-Path $root $_)).Length } -Descending)
    return Start-Job -ArgumentList @((Join-Path $vs 'VC\Tools\Llvm\x64\bin\clang-tidy.exe'), $root, $buildDir, $tidyDir, $atOnce, $largestFirst) -ScriptBlock {
        param($tidyExe, $root, $buildDir, $tidyDir, $atOnce, $files)
        Set-Location $root
        $runs = New-Object System.Collections.ArrayList
        for ($n = 0; $n -lt $files.Count; $n++) {
            while (@($runs | Where-Object { -not $_.Process.HasExited }).Count -ge $atOnce) { Start-Sleep -Milliseconds 200 }
            $out = Join-Path $tidyDir "$n.out"; $err = Join-Path $tidyDir "$n.err"
            try {
                $process = Start-Process -FilePath $tidyExe -ArgumentList @('-p', $buildDir, '--quiet', $files[$n]) -NoNewWindow -PassThru `
                    -RedirectStandardOutput $out -RedirectStandardError $err -ErrorAction Stop
            } catch {
                # One that cannot start: none of the others would either; said, not waited for.
                foreach ($run in $runs) { $run.Process.WaitForExit() }
                [pscustomobject]@{ File = $files[$n]; Out = $null; Err = $null; Exit = $null; Failed = "clang-tidy could not start: $_" }
                return
            }
            [void]$process.Handle # (kept now: without it PowerShell 5.1 may lose the exit code)
            [void]$runs.Add([pscustomobject]@{ Process = $process; Out = $out; Err = $err; File = $files[$n] })
        }
        foreach ($run in $runs) {
            $run.Process.WaitForExit()
            [pscustomobject]@{ File = $run.File; Out = $run.Out; Err = $run.Err; Exit = $run.Process.ExitCode; Failed = $null }
        }
    }
}

# clang-tidy (`tidyJob`, from Start-ClangTidy) and cppcheck on `cppFiles`,
# with `buildDir`'s compile database; checks named with `suffix`.
function Invoke-CppLint([string]$buildDir, $cppFiles, [string]$suffix, $tidyJob) {
$compileDb = Join-Path $root "$buildDir\compile_commands.json"
if ($cppFiles.Count -eq 0) {
    Add-Check "clang-tidy$suffix" $true 'no changed C++ files'
    Add-Check "cppcheck$suffix" $true 'no changed C++ files'
} else {
    # (Started by Start-ClangTidy right after the build; its output gathered
    # into one log here, file by file.)
    $tidyName = "clang-tidy$($suffix -replace '\W', '')"
    $runs = @(Receive-Job -Job $tidyJob -Wait -AutoRemoveJob)
    $tidyLog = Join-Path $outDir "$tidyName.log"
    $tidyText = foreach ($run in ($runs | Sort-Object File)) {
        "---- $($run.File): exit $($run.Exit)"
        if ($run.Failed) { $run.Failed } else { Get-Content $run.Out; Get-Content $run.Err }
    }
    $tidyText | Out-File -FilePath $tidyLog -Encoding utf8
    Write-Log "---- $tidyName (clang-tidy -p $buildDir --quiet, one per file, $($runs.Count) of $($cppFiles.Count) file(s) ran)"
    Get-Content $tidyLog | Add-Content -Path $log -Encoding utf8
    $tidy = [pscustomobject]@{ File = $tidyLog }
    $new = @(); $old = 0; $broken = @()
    foreach ($line in (Get-Content $tidy.File)) {
        if ($line -notmatch $finding) { continue }
        $file = $Matches.file; $at = [int]$Matches.line; $sev = $Matches.sev; $msg = $Matches.msg # before any other -match
        if ($sev -eq 'note') { continue }
        # A compile error means the file could not be analysed: the check is
        # void. Warnings the build makes errors (/WX) are findings like others.
        if ($sev -eq 'error' -and $msg -notmatch '\[clang-diagnostic-(?!error\])[\w-]+\]$') {
            $broken += $line; continue
        }
        if (Test-ChangedLine $file $at) { $new += $line } else { $old++ }
    }
    # Every file analysed, or the check failed: one that never ran is never a pass.
    $broken += @($runs | Where-Object { $_.Failed } | ForEach-Object { $_.Failed })
    $analysed = @($runs | Where-Object { -not $_.Failed }).Count
    if ($analysed -ne $cppFiles.Count) { $broken += "clang-tidy analysed $analysed of $($cppFiles.Count) file(s)" }
    $ok = $new.Count -eq 0 -and $broken.Count -eq 0
    Add-Check "clang-tidy$suffix" $ok ("{0} file(s); {1} finding(s) on changed lines, {2} error(s), {3} old finding(s) elsewhere{4}" -f
        $cppFiles.Count, $new.Count, $broken.Count, $old, $(if ($ok) { '' } else { "`n" + (@($broken + $new) | Select-Object -First 25) -join "`n" }))

    $cppcheckExe = 'C:\Program Files\Cppcheck\cppcheck.exe'
    if (-not (Test-Path $cppcheckExe)) {
        Add-Check "cppcheck$suffix" $false "cppcheck is not installed ($cppcheckExe)"
    } else {
        $arguments = @("--project=$compileDb", '--enable=warning,style,performance,portability', '--inline-suppr',
            '--library=qt', '--library=windows', "--library=$root\tools\cppcheck\vst3.cfg",
            '--suppress=missingIncludeSystem', '--suppress=unmatchedSuppression', '-q', '-j', '8',
            # Qt types are implicitly shared: returning one by value costs a
            # reference count, and a returned reference could dangle when the
            # object changes (the audio device's name after a reconnect).
            '--suppress=returnByReference',
            # Qt Test only runs member-function slots: test functions cannot be static.
            '--suppress=functionStatic:*/tests/*',
            '--template={file}:{line}:{column}: {severity}: {message} [{id}]')
        foreach ($c in $cppFiles) { $arguments += "--file-filter=*$c" }
        $check = Invoke-Logged "cppcheck$($suffix -replace '\W', '')" $cppcheckExe $arguments
        $new = @(); $old = 0; $broken = @()
        foreach ($line in (Get-Content $check.File)) {
            if ($line -notmatch $finding) { continue }
            $file = $Matches.file; $at = [int]$Matches.line; $sev = $Matches.sev; $msg = $Matches.msg # before any other -match
            if ($sev -eq 'information') { continue }
            if ($msg -match '\[(unknownMacro|syntaxError|internalAstError|cppcheckError|preprocessorErrorDirective)\]$') {
                $broken += $line; continue # could not analyse the file
            }
            if (Test-ChangedLine $file $at) { $new += $line } else { $old++ }
        }
        $ok = $check.Code -eq 0 -and $new.Count -eq 0 -and $broken.Count -eq 0
        Add-Check "cppcheck$suffix" $ok ("{0} file(s); {1} finding(s) on changed lines, {2} unanalysable, {3} old finding(s) elsewhere, exit {4}{5}" -f
            $cppFiles.Count, $new.Count, $broken.Count, $old, $check.Code, $(if ($ok) { '' } else { "`n" + (@($broken + $new) | Select-Object -First 25) -join "`n" }))
    }
}
}

# (With the dev build's database: it compiles every file, the live test
# control's too. Its findings are read after the tests, below.)
$cppFiles = Get-CompiledFiles 'build\dev' @()
$tidyJob = Start-ClangTidy 'build\dev' $cppFiles

# ------------------------------------------------------------ 4. QML lint
$qmlFiles = @($sources | Where-Object { $_ -match '\.qml$' })
if ($qmlFiles.Count -eq 0) {
    Add-Check 'qmllint' $true 'no changed QML files'
} else {
    $qmllint = Join-Path $env:QT_ROOT_DIR 'bin\qmllint.exe'
    # The options Qt's build writes for the module's own qmllint target
    # (import paths, resources), with only the changed files.
    $rsp = Join-Path $root 'build\dev\src\ui\.rcc\qmllint\gigchain_ui.rsp'
    $options = @(Get-Content $rsp | Where-Object { $_ -and $_ -notmatch '\.qml$' })
    $lint = Invoke-Logged 'qmllint' $qmllint ($options + @($qmlFiles | ForEach-Object { (Join-Path $root $_).Replace('\', '/') }))
    $new = @(); $old = 0
    foreach ($line in (Get-Content $lint.File)) {
        if ($line -notmatch '^(?<sev>Warning|Error|Critical): (?<file>(?:[A-Za-z]:)?[^:]+):(?<line>\d+):(?<col>\d+): (?<msg>.*)$') { continue }
        if (Test-ChangedLine $Matches.file ([int]$Matches.line)) { $new += $line } else { $old++ }
    }
    Add-Check 'qmllint' ($new.Count -eq 0) ("{0} file(s); {1} finding(s) on changed lines, {2} old finding(s) elsewhere{3}" -f
        $qmlFiles.Count, $new.Count, $old, $(if ($new.Count) { "`n" + ($new | Select-Object -First 25) -join "`n" } else { '' }))
}

# ------------------------------------------------------------ 5. tests
# The test functions of `file` (built as `exe`) a change touches: those
# changed, and those calling a changed helper (to any depth). $null: all of
# them (a new file; a change outside the test functions and the helpers,
# as a constant, the fixture, init/cleanup or an include).
# (A function here: its signature, then `{` and `}` on their own lines, at
# the start of the line or indented 4: a member of the test class.)
function Get-TouchedTestFunctions([string]$file, [string]$exe) {
    if ($changedLines[$file] -eq 'ALL') { return $null }
    $platform = $env:QT_QPA_PLATFORM
    $env:QT_QPA_PLATFORM = 'offscreen'
    $listed = @(& $exe -functions 2>$null)
    $listedCode = $LASTEXITCODE
    $env:QT_QPA_PLATFORM = $platform
    $slots = @($listed | ForEach-Object { if ("$_" -match '^\s*(\w+)\(\)\s*$') { $Matches[1] } })
    if ($listedCode -ne 0 -or $slots.Count -eq 0) { Write-Log "${exe} -functions: exit $listedCode, $($slots.Count) function(s)"; return $null }

    $text = @(Get-Content (Join-Path $root $file))
    $spans = New-Object System.Collections.ArrayList
    for ($i = 1; $i -lt $text.Count; $i++) {
        if ($text[$i] -notmatch '^( {4})?\{$') { continue }
        $close = "$($Matches[1])}"
        # Its signature and the comment above it: the lines up to a blank one
        # or the end of what came before.
        $first = $i - 1
        while ($first -gt 0 -and $text[$first - 1] -match '\S' -and
            ($text[$first - 1] -match '^\s*//' -or $text[$first - 1] -notmatch '[;{}:]\s*$')) { $first-- }
        $signature = @($text[$first..($i - 1)] | Where-Object { $_ -notmatch '^\s*//' }) -join ' '
        if ($signature -match '^\s*(template\s*<.*>\s*)?(class|struct|namespace|enum|union)\b' -or $signature -match '=\s*$') { continue } # (not a function: its members are looked at)
        $last = $i + 1
        while ($last -lt $text.Count -and $text[$last] -ne $close) { $last++ }
        if ($last -ge $text.Count) { continue }
        $name = [regex]::Match($signature, '(\w+)\s*\(').Groups[1].Value
        $body = if ($last -gt $i + 1) { $text[($i + 1)..($last - 1)] -join "`n" } else { '' }
        [void]$spans.Add([pscustomobject]@{ Name = $name; First = $first + 1; Last = $last + 1; Body = $body })
        $i = $last
    }

    $touched = New-Object 'System.Collections.Generic.HashSet[string]'
    $places = @(@($changedLines[$file] | ForEach-Object { [pscustomobject]@{ At = $_; Deleted = $false } }) +
        @($deletedAt[$file] | ForEach-Object { [pscustomobject]@{ At = $_; Deleted = $true } }))
    foreach ($place in $places) {
        $at = $place.At
        # (A blank line added changes nothing; where lines were taken out
        # counts even when the line before them is blank.)
        if (-not $place.Deleted -and $at -le $text.Count -and $text[$at - 1] -notmatch '\S') { continue }
        $span = $spans | Where-Object { $at -ge $_.First -and $at -le $_.Last } | Select-Object -First 1
        # Outside the functions (an include, a constant, which other constants
        # may be made from, the fixture's members) or in init/cleanup: all of it.
        if ($null -eq $span -or -not $span.Name -or $span.Name -match '^(init|cleanup)(TestCase)?$') { return $null }
        [void]$touched.Add($span.Name)
    }
    do { # (what calls a touched function is touched too)
        $grew = $false
        foreach ($span in $spans) {
            if (-not $span.Name -or $touched.Contains($span.Name)) { continue }
            foreach ($name in @($touched)) {
                if ($span.Body -match "\b$([regex]::Escape($name))\b") { [void]$touched.Add($span.Name); $grew = $true; break }
            }
        }
    } while ($grew)
    $run = @($slots | Where-Object { $touched.Contains($_) -or $touched.Contains("$($_)_data") }) # (a test's data is part of it)
    if ($run.Count -eq 0) { return $null }
    return , $run
}

# In the dev build: Release (sound renders at full speed, as players hear
# it), every test built, the live test control's own tests included.
$only = @{} # test program -> the functions to run (absent: all)
if ($devBuilt -and -not $allTests) {
    $path = $env:PATH
    $env:PATH = "$(Join-Path $env:QT_ROOT_DIR 'bin');$path" # (the Qt the tests run with)
    foreach ($name in $testNames) {
        $exe = Join-Path $root "build\dev\$name.exe" # (where the build puts every program)
        if (-not (Test-Path $exe)) { Write-Log "$name.exe is not in build\dev: all of its tests run"; continue }
        $functions = Get-TouchedTestFunctions $testFiles[$name] $exe
        if ($null -ne $functions) { $only[$name] = $functions }
    }
    $env:PATH = $path
}
$scope = if ($allTests) { 'every test' } else {
    "changed tests: $(if ($testNames.Count) { (@($testNames | Sort-Object) | ForEach-Object { if ($only.ContainsKey($_)) { "$_ ($($only[$_] -join ', '))" } else { "$_ (all)" } }) -join '; ' } else { 'none, the source scans only' })"
}
if (-not $devBuilt) {
    Add-Check "tests ($scope)" $false 'not run: the dev build failed'
} else {
    $arguments = @('--preset', $(if ($allTests) { 'dev-full' } else { 'dev' }), '-V')
    if ($testFilter) { $arguments += @('-R', $testFilter) }
    # (tests/RunQtTest.cmake reads these; gone again after, never left in the shell)
    foreach ($name in $only.Keys) { Set-Item "env:GIGCHAIN_TEST_FUNCTIONS_$name" ($only[$name] -join ';') }
    try { $tests = Invoke-Logged 'ctest' 'ctest' $arguments }
    finally { foreach ($name in $only.Keys) { Remove-Item "env:GIGCHAIN_TEST_FUNCTIONS_$name" } }
    $failed = @(Get-Content $tests.File | Where-Object { $_ -match '^\s*\d+ - .*\((Failed|SEGFAULT|Timeout|Exception|Not Run|Subprocess aborted)' })
    $skips = @(Get-Content $tests.File | Where-Object { $_ -match 'SKIP\s+:' })
    $total = (Get-Content $tests.File | Where-Object { $_ -match 'tests passed, \d+ tests failed out of \d+' } | Select-Object -Last 1)
    # The real-plugin test must really run, whenever it is one of them.
    $pluginViewDue = $allTests -or $testNames.Contains('tst_plugin_view')
    $pluginViewRan = @(Get-Content $tests.File | Where-Object { $_ -match 'PASS\s+: TestPluginView::' }).Count -gt 0
    $pluginViewSkipped = @($skips | Where-Object { $_ -match 'TestPluginView::' }).Count -gt 0
    $ok = $tests.Code -eq 0 -and $failed.Count -eq 0 -and [bool]$total -and (-not $pluginViewDue -or ($pluginViewRan -and -not $pluginViewSkipped))
    $detail = "$total"
    if ($failed.Count) { $detail += "`n" + ($failed -join "`n") }
    if ($pluginViewDue -and (-not $pluginViewRan -or $pluginViewSkipped)) { $detail += "`nthe real-plugin test (tst_plugin_view) did not run to completion" }
    if ($skips.Count) { $detail += "`nskipped: " + (($skips | ForEach-Object { $_.Trim() }) -join '; ') }
    if (-not $ok -and $tests.Code -ne 0 -and -not $failed.Count) { $detail += "`n" + (Get-Tail $tests.File 20) }
    Add-Check "tests ($scope)" $ok $detail
}

# ------------------------------------------------------------ 2-3. C++ lint (its findings)
Invoke-CppLint 'build\dev' $cppFiles '' $tidyJob

Save-Result $false
