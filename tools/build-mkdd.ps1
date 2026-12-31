# Builds mkdd in one go from the source, as the APB recomp's
# build-apb.ps1: configures (the first time), lifts your disc's main.dol and
# builds the game. Run it again after a `git pull`: only what changed is
# rebuilt.
#
#   powershell -ExecutionPolicy Bypass -File tools\build-mkdd.ps1 [-Disc <image or folder>] [-Run] [-Pull] [-ChooseDisc]
#
# The disc is your own copy (USA, GM4E01; the European GM4P01 is taken too,
# experimental): an image (.iso, .gcm, .ciso, .gcz, .rvz, .wia, .tgc),
# also in an archive or in parts, or a folder extracted from one (docs/disc.md).
#
# On Windows, "Play Double Dash.bat" and "Update Double Dash.bat" in the
# project's folder run it for you: double-click them. It needs Visual Studio
# 2022 17.10 or newer (with "Desktop development with C++") and finds its
# CMake and Git itself, from any window. With no -Disc it uses the disc it
# used last (build-game\disc-folder.txt), else asks with a file picker.
# -Run starts the game after; -Pull fetches the latest code first; -Play
# starts it straight away if it's already built.
param(
    [string]$Disc = "",
    [switch]$Run,
    [switch]$Pull,
    [switch]$ChooseDisc,
    [switch]$Play      # start the game if it's built (Play Double Dash.bat); else build it, then start it
)
$ErrorActionPreference = "Stop"
trap {   # any failure: say what in one red line, and end with an error code
    Write-Host ""
    Write-Host "Stopped: $_" -ForegroundColor Red
    exit 1
}
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root "build-game"
$discFile = Join-Path $build "disc-folder.txt"
$explicitDisc = $PSBoundParameters.ContainsKey("Disc")
if ($explicitDisc -and -not $Disc) { throw "-Disc needs the path to an image or extracted folder." }

# A system folder or any of its disc metadata files denotes the extracted disc above it.
function Resolve-Disc([string]$path) {
    if (-not $path) { return "" }
    $item = Get-Item -LiteralPath $path -Force -ErrorAction SilentlyContinue
    if ($item -is [IO.FileInfo]) {
        if ($item.Directory.Name -eq "sys" -and
            @("main.dol", "boot.bin", "fst.bin", "bi2.bin", "apploader.img") -contains $item.Name) {
            return $item.Directory.Parent.FullName
        }
        return $item.FullName
    }
    if ($item -is [IO.DirectoryInfo]) {
        if ($item.Name -eq "sys" -and (Test-Path -LiteralPath (Join-Path $item.FullName "main.dol") -PathType Leaf)) {
            return $item.Parent.FullName
        }
        return $item.FullName
    }
    return ""
}

if ($explicitDisc) {
    $requested = Resolve-Disc $Disc
    if (-not $requested) { throw "$Disc isn't there." }
    $Disc = $requested
}

function Read-GameSelection([string]$path) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { return "" }
    $saved = [IO.File]::ReadAllText($path).TrimEnd([char[]]"`r`n")
    if ($saved -and -not [IO.Path]::IsPathRooted($saved)) { return (Join-Path $root $saved) }
    return $saved
}

# Start-Process joins ArgumentList into one command line. Escape quotes and
# double the backslashes immediately before a quote, including the closing one.
function Quote-GamePath([string]$path) {
    $escaped = [regex]::Replace($path, '(\\*)"', '$1$1\"')
    '"' + [regex]::Replace($escaped, '(\\+)$', '$1$1') + '"'
}

function Publish-BuildFile([string]$staged, [string]$target) {
    if ([IO.File]::Exists($target)) {
        [IO.File]::Replace($staged, $target, [NullString]::Value)
    } else {
        [IO.File]::Move($staged, $target)
    }
}

function Find-BuildProgram([string]$directory, [string]$name) {
    $cacheFile = Join-Path $directory "CMakeCache.txt"
    $release = Join-Path $directory "Release/$name"
    $single = Join-Path $directory $name
    $paths = if (Test-Path -LiteralPath $cacheFile -PathType Leaf) {
        if (Select-String -LiteralPath $cacheFile -Pattern '^CMAKE_CONFIGURATION_TYPES:[^=]+=.+' -Quiet) { $release } else { $single }
    } else { @($release, $single) }
    return $paths | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
}

$onWindows = ($PSVersionTable.PSEdition -eq "Desktop") -or $IsWindows   # Windows PowerShell 5.1 has no $IsWindows

if ($Play -and -not $Disc -and -not $ChooseDisc -and -not $Pull) {
    $extension = if ($onWindows) { ".exe" } else { "" }
    $built = Find-BuildProgram $build "mkdd$extension"
    if ($built -and (Test-Path -LiteralPath $discFile -PathType Leaf)) {
        $last = (Read-GameSelection $discFile)
        $readyDisc = Resolve-Disc $last
        if (-not $readyDisc) { throw "The remembered disc has moved ($last): use -ChooseDisc to select it again." }
        Start-Process -FilePath $built -ArgumentList (Quote-GamePath $readyDisc) -WorkingDirectory (Split-Path -Parent $built)
        exit 0
    }
    Write-Host "Mario Kart: Double Dash!! isn't built yet: building it now. The first build takes 10 to 40 minutes."
    $Run = $true
}

if ($Play) { $Run = $true }

function Invoke-Step([string]$what, [string]$exe, [string[]]$arguments) {
    Write-Host "== $what" -ForegroundColor Cyan
    & $exe @arguments
    if ($LASTEXITCODE -ne 0) { throw "$what failed (exit code $LASTEXITCODE)" }
}

# CMake and Git: on the PATH, else the ones Visual Studio installs, else the usual places.
function Add-Tool([string]$name, [string[]]$folders) {
    if (Get-Command $name -ErrorAction SilentlyContinue) { return $true }
    foreach ($f in $folders) {
        if ($f -and (Test-Path -LiteralPath (Join-Path $f "$name.exe"))) {
            $env:PATH = "$f;$env:PATH"
            return $true
        }
    }
    return $false
}
function Find-VisualStudio([string]$vswhere, [bool]$forNewBuild) {
    if (-not (Test-Path -LiteralPath $vswhere -PathType Leaf)) { return "" }
    $arguments = @("-latest", "-products", "*")
    # A cached build already chose its compiler. There we only look for bundled CMake and Git.
    if ($forNewBuild) {
        $arguments += @("-version", "[17.10,18.0)", "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64")
    }
    & $vswhere @arguments -property installationPath | Select-Object -First 1
}
$cache = Join-Path $build "CMakeCache.txt"
$newBuild = -not (Test-Path -LiteralPath $cache -PathType Leaf)
if ($onWindows) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    $vs = Find-VisualStudio $vswhere $newBuild
    if ($newBuild -and -not $vs) { throw "Visual Studio 2022 17.10 or newer with x64 C++ tools wasn't found. Install it with 'Desktop development with C++'." }
    $ide = if ($vs) { Join-Path $vs "Common7\IDE\CommonExtensions\Microsoft" } else { "" }
    $haveCmake = Add-Tool "cmake" @($(if ($ide) { Join-Path $ide "CMake\CMake\bin" }), (Join-Path $env:ProgramFiles "CMake\bin"))
    $haveGit = Add-Tool "git" @((Join-Path $env:ProgramFiles "Git\cmd"), $(if ($ide) { Join-Path $ide "TeamFoundation\Team Explorer\Git\cmd" }))
    if (-not $haveCmake) { throw "CMake wasn't found. In the Visual Studio Installer, add 'C++ CMake tools for Windows'." }
    if (-not $haveGit) { throw "Git wasn't found. Install Git for Windows (git-scm.com), or add 'Git for Windows' in the Visual Studio Installer." }
} elseif (-not (Get-Command cmake -ErrorAction SilentlyContinue)) {
    throw "CMake isn't installed."
}

if ($Pull) {
    Write-Host "== Getting the latest code" -ForegroundColor Cyan
    & git -C $root pull --ff-only
    if ($LASTEXITCODE -ne 0) { throw "git pull failed (exit code $LASTEXITCODE). If you changed files in the project folder, that's why." }
}

# Ask for the disc: an image, or any file in an extracted disc's sys folder. "" if nothing was chosen.
function Select-Disc {
    Add-Type -AssemblyName System.Windows.Forms
    $dialog = New-Object System.Windows.Forms.OpenFileDialog
    $dialog.Title = "Choose your Mario Kart: Double Dash!! disc: the image (.iso, .gcm, .ciso, .gcz, .rvz, .wia, .tgc, also in an archive or in parts), or sys\main.dol of an extracted disc"
    $dialog.Filter = "GameCube discs (*.iso;*.gcm;*.ciso;*.gcz;*.rvz;*.wia;*.zip;*.7z;main.dol)|*.iso;*.gcm;*.ciso;*.gcz;*.rvz;*.wia;*.tgc;*.zip;*.7z;*.gz;*.xz;*.zst;*.bz2;*.001;*.part1;*.z01;main.dol|All files (*.*)|*.*"
    if ($dialog.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) { return "" }
    return $dialog.FileName
}
# What the recompiler says of a disc: "" if it is supported, else why not.
function Test-Disc([string]$tool, [string]$path) {
    $saved = $ErrorActionPreference
    try {
        $ErrorActionPreference = "Continue"   # Windows PowerShell 5.1 turns redirected error output into errors
        $text = & $tool identify $path --json 2>&1 | ForEach-Object { "$_" } | Out-String
        $code = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $saved
    }
    try {
        $info = $text | ConvertFrom-Json -ErrorAction Stop
    } catch {
        $info = $null
    }
    if ($code -ne 0) {
        if ($info.message) { return $info.message }
        $reason = $text.Trim() -replace "^(qilin|qilin-disc): ", ""
        if ($reason) { return $reason }
        return "qilin could not identify the disc (exit code $code)"
    }
    if (-not $info) { return "qilin returned invalid disc metadata" }
    if ($info.ok -isnot [bool] -or $info.checked -isnot [bool]) { return "qilin returned incomplete disc metadata" }
    if (-not $info.ok) { return $(if ($info.message) { $info.message } else { "qilin rejected this disc" }) }
    if (-not $info.id -or -not $info.version) { return "qilin returned incomplete disc metadata" }
    if (-not $info.checked -and $info.message) { Write-Host $info.message -ForegroundColor Yellow }
    return ""
}

function Get-BuildDisc([string]$tool, [string]$candidate, [bool]$explicit, [bool]$canChoose) {
    while ($true) {
        $resolved = Resolve-Disc $candidate
        if ($resolved) {
            $reason = Test-Disc $tool $resolved
            if (-not $reason) { return $resolved }
            $failure = "$resolved can't be used: $reason"
        } elseif ($candidate) {
            $failure = "$candidate isn't there."
        } else {
            $failure = "give the disc with -Disc <image or extracted folder>"
        }
        if ($explicit -or -not $canChoose) { throw $failure }
        if ($candidate) { Write-Host $failure -ForegroundColor Yellow }
        $candidate = Select-Disc
        if (-not $candidate) { throw "no disc chosen" }
    }
}

# Built for this PC's own processor (QILIN_NATIVE: AVX2 and FMA where it has them).
$configure = @("-S", $root, "-B", $build, "-DQILIN_NATIVE=ON")
if ($onWindows -and $newBuild) {
    $configure += @("-G", "Visual Studio 17 2022", "-A", "x64", "-DCMAKE_GENERATOR_INSTANCE=$vs")
}
if (-not $onWindows) { $configure += "-DCMAKE_BUILD_TYPE=Release" }
# The disc is read where it lies (docs/disc.md): qilin-disc, built first, says what it is and
# copies its main.dol out for the build.
Invoke-Step "Configuring" "cmake" ($configure + "-DQILIN_GAME_DOL=")
Invoke-Step "Building the disc tools" "cmake" @("--build", $build, "--config", "Release", "--target", "qilin", "qilin_disc_tool")
$exe = if ($onWindows) { ".exe" } else { "" }
$discTool = Find-BuildProgram $build "qilin-disc$exe"
if (-not $discTool) { throw "built, but qilin-disc$exe isn't where it should be" }
$identifyTool = Find-BuildProgram $build "qilin$exe"
if (-not $identifyTool) { throw "built, but qilin$exe isn't where it should be" }

# The disc: the one used last, else ask (until one is the supported game).
if (-not $Disc -and -not $ChooseDisc) { $Disc = Read-GameSelection $discFile }
$Disc = Get-BuildDisc $identifyTool $Disc $explicitDisc $onWindows
# Its main.dol, replaced only when it differs: the game's code is lifted again only for a different disc.
$dol = Join-Path $build "main.dol"
$dolStage = "$dol.$([Guid]::NewGuid().ToString('N')).new"
try {
    Invoke-Step "Reading the disc's main.dol" $discTool @("dol", $Disc, $dolStage)
    if ((Get-Item -LiteralPath $dolStage).Length -le 0) { throw "The disc tool produced an empty main.dol" }
    # Compared by SHA-256 to avoid relifting unchanged code.
    $same = (Test-Path -LiteralPath $dol -PathType Leaf) -and ((Get-Item -LiteralPath $dol).Length -eq (Get-Item -LiteralPath $dolStage).Length) -and
            ((Get-FileHash -LiteralPath $dol -Algorithm SHA256).Hash -eq (Get-FileHash -LiteralPath $dolStage -Algorithm SHA256).Hash)
    if (-not $same) { Publish-BuildFile $dolStage $dol }
} finally {
    [IO.File]::Delete($dolStage)
}
# An older build folder kept the USA plan in its cache (QILIN_GAME_PLAN, once data/GM4E01/plan.tsv): cleared, so
# the lift takes main.dol's own build's plan (--plans data), the European release's too.
$gameConfigure = $configure + "-DQILIN_GAME_DOL=$dol"
if ((Test-Path -LiteralPath $cache) -and (Select-String -LiteralPath $cache -Pattern '^QILIN_GAME_PLAN:FILEPATH=.*data/GM4E01/plan\.tsv$' -Quiet)) {
    $gameConfigure += "-DQILIN_GAME_PLAN="
}
Invoke-Step "Configuring for the game" "cmake" $gameConfigure
Invoke-Step "Building Mario Kart: Double Dash!! (the first time lifts and compiles the whole game: 10 to 40 minutes)" "cmake" @("--build", $build, "--config", "Release", "--target", "mkdd", "--parallel")
$game = Find-BuildProgram $build "mkdd$exe"
if (-not $game) { throw "built, but mkdd$exe isn't where it should be" }

# Commit the selection only after both compilation and finding the output succeed.
$selectionStage = "$discFile.$([Guid]::NewGuid().ToString('N')).tmp"
try {
    [IO.File]::WriteAllText($selectionStage, $Disc)
    Publish-BuildFile $selectionStage $discFile
} finally {
    [IO.File]::Delete($selectionStage)
}
Write-Host "Built: $game" -ForegroundColor Green
if ($Run) {
    Write-Host "Starting Mario Kart: Double Dash!!..."
    Start-Process -FilePath $game -ArgumentList (Quote-GamePath $Disc) -WorkingDirectory (Split-Path -Parent $game)
} else {
    Write-Host "Run it with:  & `"$game`" `"$Disc`""
}
