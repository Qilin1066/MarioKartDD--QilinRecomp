$ErrorActionPreference = "Stop"

# Load the helpers without configuring a build or opening the file picker.
$script = Join-Path (Split-Path -Parent $PSScriptRoot) "build-mkdd.ps1"
$tokens = $null
$parseErrors = $null
$ast = [System.Management.Automation.Language.Parser]::ParseFile($script, [ref]$tokens, [ref]$parseErrors)
if ($parseErrors.Count) { throw ($parseErrors | Out-String) }
foreach ($functionName in @("Resolve-Disc", "Find-VisualStudio", "Test-Disc", "Read-GameSelection", "Publish-BuildFile", "Get-BuildDisc", "Quote-GamePath", "Find-BuildProgram")) {
    $definition = $ast.Find({
        param($node)
        $node -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq $functionName
    }, $false)
    if (-not $definition) { throw "$functionName was not found in $script" }
    . ([ScriptBlock]::Create($definition.Extent.Text))
}

function Assert-Resolved([string]$inputPath, [string]$expected) {
    $result = Resolve-Disc $inputPath
    if ($result -cne $expected) {
        throw "Resolve-Disc '$inputPath' returned '$result', expected '$expected'"
    }
}

$folder = Join-Path ([IO.Path]::GetTempPath()) ("qilin-disc-path-" + [Guid]::NewGuid().ToString("N"))
$root = $folder
$systemFolder = Join-Path $folder "sys"
$imageName = "Double Dash [USA].ciso"
$image = Join-Path $folder $imageName
$dol = Join-Path $systemFolder "main.dol"
$vswhere = Join-Path $folder "vswhere fixture.ps1"
$discTool = Join-Path $folder "qilin-disc fixture.ps1"
$selection = Join-Path $folder "disc-folder.txt"
$staged = Join-Path $folder "selection stage.txt"
$cacheFile = Join-Path $folder "CMakeCache.txt"
$single = Join-Path $folder "mkdd.exe"
$releaseFolder = Join-Path $folder "Release"
$multi = Join-Path $releaseFolder "mkdd.exe"
$null = [IO.Directory]::CreateDirectory($systemFolder)
try {
    [IO.File]::WriteAllText($image, "")
    [IO.File]::WriteAllText($dol, "")
    Push-Location -LiteralPath $folder
    try {
        Assert-Resolved $imageName $image
        Assert-Resolved (Join-Path "sys" "main.dol") $folder
        Assert-Resolved "sys" $folder
        Assert-Resolved "." $folder
        Assert-Resolved "missing.ciso" ""
    } finally {
        Pop-Location
    }

    if (Find-VisualStudio $vswhere $true) {
        throw "Visual Studio lookup unexpectedly succeeded without vswhere"
    }
    [IO.File]::WriteAllText($vswhere, '$args -join "|"')
    $firstBuild = Find-VisualStudio $vswhere $true
    if ($firstBuild -cne "-latest|-products|*|-version|[17.10,18.0)|-requires|Microsoft.VisualStudio.Component.VC.Tools.x86.x64|-property|installationPath") {
        throw "Unexpected vswhere arguments for a new build: $firstBuild"
    }
    $cachedBuild = Find-VisualStudio $vswhere $false
    if ($cachedBuild -cne "-latest|-products|*|-property|installationPath") {
        throw "Unexpected vswhere arguments for a cached build: $cachedBuild"
    }

    [IO.File]::WriteAllText($discTool, 'exit 7')
    if ((Test-Disc $discTool $image) -notlike "*exit code 7*") {
        throw "A silent disc-tool failure must reject the disc"
    }
    [IO.File]::WriteAllLines($discTool, @('''{"ok":false,"message":"cannot open image"}''', 'exit 8'))
    if ((Test-Disc $discTool $image) -cne "cannot open image") {
        throw "Disc-tool diagnostics must remain visible"
    }
    [IO.File]::WriteAllLines($discTool, @('"invalid JSON"', 'exit 0'))
    if ((Test-Disc $discTool $image) -notlike "*invalid disc metadata*") {
        throw "Successful disc-tool output must be valid JSON"
    }
    [IO.File]::WriteAllLines($discTool, @("'{}'", 'exit 0'))
    if ((Test-Disc $discTool $image) -notlike "*incomplete disc metadata*") {
        throw "Disc-tool output must identify the disc"
    }
    [IO.File]::WriteAllLines($discTool, @(
        'if ($args.Count -ne 3 -or $args[0] -ne "identify" -or $args[2] -ne "--json") { exit 6 }',
        '''{"ok":true,"id":"GM4E01","version":"1","checked":false,"message":"an experimental revision"}''', 'exit 0'))
    if (Test-Disc $discTool $image) {
        throw "The source wrapper rejected a revision supported by the shared recompiler check"
    }

    function Select-Disc { throw "the picker was unexpectedly invoked" }
    try {
        $null = Get-BuildDisc $discTool (Join-Path $folder "missing") $true $true
        throw "An invalid explicit path was accepted"
    } catch {
        if ($_ -notlike "*isn't there*") { throw }
    }

    [IO.File]::WriteAllText($selection, "the path ends in an intentional space `r`n", [Text.UTF8Encoding]::new($true))
    if ((Read-GameSelection $selection) -cne (Join-Path $root "the path ends in an intentional space ")) {
        throw "A remembered path lost trailing whitespace or retained its BOM and line ending"
    }
    [IO.File]::WriteAllText($staged, "new selection")
    Publish-BuildFile $staged $selection
    $publishedSelection = Join-Path $root "new selection"
    if ((Read-GameSelection $selection) -cne $publishedSelection -or [IO.File]::Exists($staged)) {
        throw "Publishing a staged selection did not replace the old file"
    }
    [IO.File]::WriteAllText($staged, "must not replace a locked selection")
    $held = [IO.File]::Open($selection, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::Read)
    try {
        $failed = $false
        try { Publish-BuildFile $staged $selection } catch { $failed = $true }
        if (-not $failed -or (Read-GameSelection $selection) -cne $publishedSelection) {
            throw "Failed publication changed the locked file"
        }
    } finally {
        $held.Dispose()
    }
    if ((Quote-GamePath 'C:\') -cne '"C:\\"' -or (Quote-GamePath '/game/"quoted" path') -cne '"/game/\"quoted\" path"') {
        throw "Game path arguments did not correctly quote a root or embedded double quotes"
    }
    $null = [IO.Directory]::CreateDirectory($releaseFolder)
    [IO.File]::WriteAllText($single, "")
    [IO.File]::WriteAllText($multi, "")
    [IO.File]::WriteAllText($cacheFile, "CMAKE_GENERATOR:INTERNAL=Ninja")
    if ((Find-BuildProgram $folder "mkdd.exe") -cne $single) { throw "Single-config builds selected a stale Release executable" }
    [IO.File]::WriteAllText($cacheFile, "CMAKE_CONFIGURATION_TYPES:STRING=Debug;Release")
    if ((Find-BuildProgram $folder "mkdd.exe") -cne $multi) { throw "Multi-config build did not select its Release executable" }
} finally {
    [IO.File]::Delete($discTool)
    [IO.File]::Delete($vswhere)
    [IO.File]::Delete($dol)
    [IO.File]::Delete($image)
    [IO.File]::Delete($selection)
    [IO.File]::Delete($staged)
    [IO.File]::Delete($single)
    [IO.File]::Delete($cacheFile)
    if ([IO.Directory]::Exists($releaseFolder)) {
        [IO.File]::Delete($multi)
        [IO.Directory]::Delete($releaseFolder)
    }
    [IO.Directory]::Delete($systemFolder)
    [IO.Directory]::Delete($folder)
}
Write-Host "Double Dash disc paths, disc diagnostics, and Visual Studio discovery passed."
