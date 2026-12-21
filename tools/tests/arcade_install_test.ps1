param(
    [Parameter(Mandatory)][string]$CMake,
    [Parameter(Mandatory)][string]$BuildDirectory
)

$ErrorActionPreference = 'Stop'
$root = Join-Path ([IO.Path]::GetTempPath()) ("qilin arcade package " + [Guid]::NewGuid())
$kit = Join-Path $root 'kit'
$arcade = Join-Path $kit 'arcade'
$tools = Join-Path $arcade 'tools'
$roms = Join-Path $root 'ROMs'
$batch = Join-Path $arcade 'Play Mario Kart Arcade GP.bat'
$script = Join-Path $tools 'play-arcade.ps1'
$image = Join-Path $roms 'Arcade GP 2 Japan.gcm'

try {
    & $CMake --install $BuildDirectory --prefix $root --component mkdd_arcade
    if ($LASTEXITCODE -ne 0) { throw "Failed to install the arcade component." }
    $installed = @(Get-ChildItem -LiteralPath $root -Recurse -File | ForEach-Object FullName)
    if ($installed.Count -ne 2 -or $batch -notin $installed -or $script -notin $installed) {
        throw "The arcade component did not install exactly the batch launcher and script."
    }

    [void][IO.Directory]::CreateDirectory($roms)
    $bytes = [byte[]]::new(0x70C)
    [Array]::Copy([Text.Encoding]::ASCII.GetBytes('GGPJ02'), $bytes, 6)
    [Array]::Copy([byte[]]@(0xC2, 0x33, 0x9F, 0x3D), 0, $bytes, 0x1C, 4)
    # DOL header at 0x500, one text word at 0x600, and a root file-table entry at 0x700.
    [Array]::Copy([byte[]]@(0, 0, 5, 0, 0, 0, 7, 0, 0, 0, 0, 12), 0, $bytes, 0x420, 12)
    [Array]::Copy([byte[]]@(0, 0, 1, 0), 0, $bytes, 0x500, 4)
    [Array]::Copy([byte[]]@(0x80, 0, 0x31, 0), 0, $bytes, 0x548, 4)
    $bytes[0x593] = 4
    [Array]::Copy([byte[]]@(0x80, 0, 0x31, 0), 0, $bytes, 0x5E0, 4)
    $bytes[0x700] = 1
    $bytes[0x70B] = 1
    [IO.File]::WriteAllBytes($image, $bytes)
    $report = & $batch -List | ConvertFrom-Json
    if ($LASTEXITCODE -ne 0 -or $report.games.Count -ne 3 -or $report.games[2].images[0] -cne $image) {
        throw "The installed launcher did not find ROMs in the package root."
    }
    Write-Host 'The installed arcade launcher found the game without a source checkout.'
} finally {
    foreach ($file in @($image, $script, $batch)) {
        if ([IO.File]::Exists($file)) { [IO.File]::Delete($file) }
    }
    foreach ($directory in @($tools, $arcade, $kit, $roms, $root)) {
        if ([IO.Directory]::Exists($directory)) { [IO.Directory]::Delete($directory) }
    }
}
