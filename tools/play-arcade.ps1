[CmdletBinding(DefaultParameterSetName = 'Library')]
param(
    [Parameter(ParameterSetName = 'Library')]
    [ValidateSet('gp', 'gp2-us', 'gp2-jp')]
    [string]$Game,
    [Parameter(ParameterSetName = 'Image', Mandatory)]
    [string]$Image,
    [Parameter(ParameterSetName = 'Inventory', Mandatory)]
    [switch]$List,
    [string]$DolphinPath = $env:QILIN_ARCADE_DOLPHIN,
    [string]$RomDirectory,
    [string]$DolphinUserDirectory,
    # Wait for Enter after an error, so a console the launcher opened doesn't close before it is read.
    [switch]$PauseOnError
)

$ErrorActionPreference = 'Stop'
trap {
    if (-not $PauseOnError) { break }  # (called from a script: the error goes on to it, as thrown)
    Write-Host $_ -ForegroundColor Red
    [void](Read-Host 'Press Enter to close')
    exit 1
}
$games = [ordered]@{
    'gp'     = @{ Id = 'GGPE01'; Name = 'Mario Kart Arcade GP (USA)' }
    'gp2-us' = @{ Id = 'GGPE02'; Name = 'Mario Kart Arcade GP 2 (USA)' }
    'gp2-jp' = @{ Id = 'GGPJ02'; Name = 'Mario Kart Arcade GP 2 (Japan)' }
}

function Get-DefaultRomDirectory {
    $launcher = Split-Path -Parent $PSScriptRoot
    $parent = Split-Path -Parent $launcher
    if ((Split-Path -Leaf $launcher) -eq 'arcade' -and (Split-Path -Leaf $parent) -eq 'kit') {
        return (Join-Path (Split-Path -Parent $parent) 'ROMs')
    }
    return (Join-Path $parent 'ROMs')
}

function Read-DiscInteger([byte[]]$Bytes, [int]$Offset) {
    return [Net.IPAddress]::NetworkToHostOrder([BitConverter]::ToInt32($Bytes, $Offset))
}

function Assert-ArcadeFileTable([byte[]]$Table, [long]$ImageSize) {
    if ($Table.Length -lt 12 -or $Table[0] -ne 1 -or (Read-DiscInteger $Table 4) -ne 0) {
        throw [IO.InvalidDataException]::new('The arcade file table has no root directory.')
    }
    $count = Read-DiscInteger $Table 8
    if ($count -lt 1 -or [long]$count * 12 -gt $Table.Length) {
        throw [IO.InvalidDataException]::new('The arcade file table entry count exceeds its size.')
    }

    $namesOffset = $count * 12
    $lastTerminator = [Array]::LastIndexOf($Table, [byte]0)
    $directories = [Collections.Generic.Stack[object]]::new()
    $directories.Push(@{ Index = 0; End = $count })
    for ($i = 1; $i -lt $count; $i++) {
        while ($directories.Peek().End -eq $i) { [void]$directories.Pop() }
        $at = $i * 12
        $name = $namesOffset + (([int]$Table[$at + 1] -shl 16) -bor ([int]$Table[$at + 2] -shl 8) -bor $Table[$at + 3])
        if ($name -ge $lastTerminator -or $Table[$name] -eq 0) {
            throw [IO.InvalidDataException]::new("Arcade file table entry $i has an empty or unterminated name.")
        }
        $start = [Net.IPAddress]::NetworkToHostOrder([BitConverter]::ToInt32($Table, $at + 4))
        $endOrSize = [Net.IPAddress]::NetworkToHostOrder([BitConverter]::ToInt32($Table, $at + 8))
        switch ($Table[$at]) {
            0 {
                if ($start -lt 0 -or $endOrSize -lt 0 -or [long]$start + $endOrSize -gt $ImageSize) {
                    throw [IO.InvalidDataException]::new("Arcade file table entry $i points outside the image.")
                }
            }
            1 {
                $parent = $directories.Peek()
                if ($start -ne $parent.Index -or $endOrSize -le $i -or $endOrSize -gt $parent.End) {
                    throw [IO.InvalidDataException]::new("Arcade directory entry $i has an invalid parent or range.")
                }
                $directories.Push(@{ Index = $i; End = $endOrSize })
            }
            default { throw [IO.InvalidDataException]::new("Arcade file table entry $i has an invalid type.") }
        }
    }
}

# The ID in a compressed image (.rvz, .wia) or one with its empty parts left out (.ciso), which Dolphin reads itself:
# the disc's first bytes are kept as they are, in the format's own header or its first block.
function Read-PackedArcadeDiscId([IO.BinaryReader]$Reader, [byte[]]$Header) {
    $length = $Reader.BaseStream.Length
    if ([Text.Encoding]::ASCII.GetString($Header, 0, 4) -ceq 'CISO') {
        if ($Header[8] -ne 1) { return }
        $at = 0x8000
    } else {
        $whole = ([long](Read-DiscInteger $Header 0x2C) -shl 32) -bor ([long](Read-DiscInteger $Header 0x30) -band 0xFFFFFFFFL)
        $at = 0x58
    }
    $Reader.BaseStream.Position = $at
    $start = $Reader.ReadBytes(0x20)
    if ($start.Length -lt 0x20) { return }
    $id = [Text.Encoding]::ASCII.GetString($start, 0, 6)
    if ($id -cnotin $games.Values.Id) { return }
    if ([BitConverter]::ToString($start, 28, 4) -ne 'C2-33-9F-3D') {
        throw [IO.InvalidDataException]::new('The arcade image has an invalid GameCube disc signature.')
    }
    if ($whole -and $length -lt $whole) {
        throw [IO.InvalidDataException]::new("The arcade image is cut short: $length of its $whole bytes are there.")
    }
    return $id
}

function Read-ArcadeDiscId([IO.FileInfo]$Image) {
    $reader = [IO.BinaryReader]::new($Image.OpenRead())
    try {
        $header = $reader.ReadBytes(0x42C)
        if ($header.Length -lt 6) { return }
        if ($header.Length -ge 0x34 -and [Text.Encoding]::ASCII.GetString($header, 0, 4) -cin @("RVZ$([char]1)", "WIA$([char]1)", 'CISO')) {
            return (Read-PackedArcadeDiscId $reader $header)
        }
        $id = [Text.Encoding]::ASCII.GetString($header, 0, 6)
        if ($id -cnotin $games.Values.Id) { return }
        if ($header.Length -lt 0x42C) {
            throw [IO.InvalidDataException]::new('The arcade disc header is incomplete.')
        }
        if ([BitConverter]::ToString($header, 28, 4) -ne 'C2-33-9F-3D') {
            throw [IO.InvalidDataException]::new('The arcade image has an invalid GameCube disc signature.')
        }

        # These GameCube header fields locate the executable and the disc's file table.
        $dolOffset = Read-DiscInteger $header 0x420
        $fstOffset = Read-DiscInteger $header 0x424
        $fstSize = Read-DiscInteger $header 0x428
        $length = $reader.BaseStream.Length
        if ($dolOffset -lt 0x440 -or ([long]$dolOffset + 0x100) -gt $length -or
            $fstOffset -lt 0x440 -or $fstSize -lt 12 -or ([long]$fstOffset + $fstSize) -gt $length) {
            throw [IO.InvalidDataException]::new('The arcade image has an incomplete executable or file table.')
        }
        if ($fstSize -gt 24MB) {
            throw [IO.InvalidDataException]::new('The arcade file table exceeds the supported 24 MiB limit.')
        }

        $reader.BaseStream.Position = $dolOffset
        $dol = $reader.ReadBytes(0x100)
        if ($dol.Length -ne 0x100) { throw [IO.InvalidDataException]::new('The arcade executable header is incomplete.') }
        $entry = Read-DiscInteger $dol 0xE0
        $entryInText = $false
        for ($slot = 0; $slot -lt 18; $slot++) {
            $size = Read-DiscInteger $dol (0x90 + 4 * $slot)
            if ($size -eq 0) { continue }
            $offset = Read-DiscInteger $dol (4 * $slot)
            if ($size -lt 0 -or $offset -lt 0x100 -or ([long]$dolOffset + $offset + $size) -gt $length) {
                throw [IO.InvalidDataException]::new('An arcade executable section extends outside the image.')
            }
            $address = Read-DiscInteger $dol (0x48 + 4 * $slot)
            if ($slot -lt 7 -and $entry -ge $address -and [long]$entry - $address -lt $size) { $entryInText = $true }
        }
        if (-not $entryInText) { throw [IO.InvalidDataException]::new('The arcade executable entry point is outside its code sections.') }
        if ($entry % 4) { throw [IO.InvalidDataException]::new('The arcade executable entry point is not word-aligned.') }

        $reader.BaseStream.Position = $fstOffset
        $table = $reader.ReadBytes($fstSize)
        if ($table.Length -ne $fstSize) { throw [IO.InvalidDataException]::new('The arcade file table was cut short.') }
        Assert-ArcadeFileTable $table $length
        return $id
    } finally {
        $reader.Dispose()
    }
}

function Select-ArcadeOption([string[]]$Labels, [string]$Prompt) {
    for ($i = 0; $i -lt $Labels.Count; $i++) {
        Write-Host "$($i + 1). $($Labels[$i])"
    }
    while ($true) {
        $selection = Read-Host "$Prompt, or press Enter to exit"
        if ([string]::IsNullOrWhiteSpace($selection)) { return }
        $choice = 0
        if ([int]::TryParse($selection, [ref]$choice) -and $choice -ge 1 -and $choice -le $Labels.Count) {
            return ($choice - 1)
        }
        Write-Host "Choose a number from 1 to $($Labels.Count)."
    }
}

function Get-ArcadeLibrary([string]$Directory) {
    if (-not (Test-Path -LiteralPath $Directory -PathType Container)) {
        throw "Arcade ROM folder not found: $Directory"
    }
    $result = @{ Images = @{}; Issues = [Collections.Generic.List[object]]::new() }
    # (Discs sorted into folders of their own too.)
    foreach ($candidate in Get-ChildItem -LiteralPath $Directory -Force -File -Recurse -Depth 2 -ErrorAction SilentlyContinue) {
        if ($candidate.Extension -notin @('.iso', '.gcm', '.rvz', '.wia', '.ciso')) { continue }
        try {
            $id = Read-ArcadeDiscId $candidate
        } catch [IO.IOException], [IO.InvalidDataException], [UnauthorizedAccessException] {
            $result.Issues.Add([ordered]@{
                path = $candidate.FullName
                error = $_.Exception.GetBaseException().Message
            })
            continue
        }
        if ($id) {
            $result.Images[$id] += @($candidate)
        }
    }
    return $result
}

function Select-ArcadeImage([string]$Directory, [string]$Game) {
    $library = Get-ArcadeLibrary $Directory
    foreach ($issue in $library.Issues) {
        Write-Warning "Could not read $([IO.Path]::GetFileName($issue.path)): $($issue.error)"
    }
    $imagesById = $library.Images
    $interactive = -not $Game
    if ($interactive) {
        $available = @($games.Keys | Where-Object { $imagesById.ContainsKey($games[$_].Id) })
        if (-not $available.Count) {
            throw "No Arcade GP or Arcade GP 2 disc image (.iso, .gcm, .rvz, .wia or .ciso) found in $Directory."
        }
        $choice = Select-ArcadeOption ($available | ForEach-Object { $games[$_].Name }) 'Choose a game number'
        if ($null -eq $choice) { return }
        $Game = $available[$choice]
    }

    $entry = $games[$Game]
    $matching = $imagesById[$entry.Id]
    if (-not $matching) {
        throw "$($entry.Name) ($($entry.Id)) was not found in $Directory."
    }
    $choice = 0
    if ($matching.Count -gt 1) {
        if (-not $interactive) {
            throw "More than one image in $Directory has ID $($entry.Id). Use -Image to choose the intended file."
        }
        $matching = @($matching | Sort-Object Name)
        $choice = Select-ArcadeOption $matching.Name "Choose the image for $($entry.Name)"
        if ($null -eq $choice) { return }
    }
    return @{ Image = $matching[$choice]; Game = $entry }
}

function Get-DolphinUserPath([IO.FileInfo]$Dolphin) {
    # Match Dolphin's Windows precedence so its existing cabinet settings are used.
    $settings = 'HKEY_CURRENT_USER\Software\Dolphin Emulator'
    $localUser = [Microsoft.Win32.Registry]::GetValue($settings, 'LocalUserConfig', 0)
    $portable = Join-Path $Dolphin.DirectoryName 'User'
    if ($localUser -or (Test-Path -LiteralPath (Join-Path $Dolphin.DirectoryName 'portable.txt') -PathType Leaf)) {
        return $portable
    }
    $customPath = [Microsoft.Win32.Registry]::GetValue($settings, 'UserConfigPath', $null)
    if ($customPath) { return $customPath }
    $documents = [Environment]::GetFolderPath('MyDocuments')
    if ($documents) {
        $legacy = Join-Path $documents 'Dolphin Emulator'
        if (Test-Path -LiteralPath $legacy -PathType Container) { return $legacy }
    }
    $appData = [Environment]::GetFolderPath('ApplicationData')
    if ($appData) { return (Join-Path $appData 'Dolphin Emulator') }
    return $portable
}

function Find-DolphinInDirectory([string]$Directory) {
    foreach ($leaf in @('Dolphin.exe', 'Dolphin-x64\Dolphin.exe', 'Dolphin-ARM64\Dolphin.exe')) {
        $candidate = Join-Path $Directory $leaf
        if (Test-Path -LiteralPath $candidate -PathType Leaf) { return $candidate }
    }
}

function Find-ManagedArcadeDolphin {
    if (-not $env:LOCALAPPDATA) { return }
    $tools = Join-Path $env:LOCALAPPDATA 'qilin\tools'
    if (-not (Test-Path -LiteralPath $tools -PathType Container)) { return }
    $installations = foreach ($folder in Get-ChildItem -LiteralPath $tools -Directory -Filter 'dolphin-arcade-*') {
        if ($folder.Name -match '^dolphin-arcade-([0-9]{4})(?:-([0-9]{1,8}))?$') {
            $serial = if ($Matches[2]) { [int]$Matches[2] } else { 0 }
            [PSCustomObject]@{ Path = $folder.FullName; Version = [version]::new([int]$Matches[1], $serial) }
        }
    }
    foreach ($candidate in ($installations | Sort-Object Version -Descending)) {
        $exe = Find-DolphinInDirectory $candidate.Path
        if ($exe) { return $exe }
    }
}

function Read-Segaboot([string]$Path, [bool]$ReadFullImage = $false) {
    $reader = [IO.BinaryReader]::new((Get-Item -LiteralPath $Path).OpenRead())
    try {
        if ($reader.BaseStream.Length -ne 2MB) {
            throw "Segaboot must be a 2 MiB SegaBoot image: $Path"
        }
        $length = if ($ReadFullImage) { 2MB } else { 96 }
        $bytes = $reader.ReadBytes($length)
        if ($bytes.Length -ne $length -or [BitConverter]::ToString($bytes, 28, 4) -ne 'C2-33-9F-3D' -or
            [Text.Encoding]::ASCII.GetString($bytes, 32, 64).Split([char]0)[0] -cne 'SegaBoot') {
            throw "The file does not have a SegaBoot disc header: $Path"
        }
        if ($ReadFullImage) { return ,$bytes }
    } finally {
        $reader.Dispose()
    }
}

function Install-Segaboot([string]$Source, [string]$UserDirectory) {
    $triforce = Join-Path $UserDirectory 'Triforce'
    $destination = Join-Path $triforce 'segaboot.gcm'
    if (Test-Path -LiteralPath $destination) {
        if (-not (Test-Path -LiteralPath $destination -PathType Leaf)) {
            throw "The SegaBoot path in the Dolphin profile must be a file: $destination"
        }
        Read-Segaboot $destination
        return
    }
    if (-not (Test-Path -LiteralPath $Source -PathType Leaf)) {
        Write-Warning "There is no segaboot.gcm in the Dolphin profile ($triforce) nor at $Source. If the game stops at a black screen or a board error, put your own there."
        return
    }
    $bytes = Read-Segaboot $Source $true

    [void][IO.Directory]::CreateDirectory($triforce)
    $staged = Join-Path $triforce ("segaboot-" + [guid]::NewGuid() + ".tmp")
    try {
        [IO.File]::WriteAllBytes($staged, $bytes)
        try {
            [IO.File]::Move($staged, $destination)
        } catch [IO.IOException] {
            if (-not (Test-Path -LiteralPath $destination -PathType Leaf)) { throw }
            Read-Segaboot $destination
            return
        }
        Write-Host "Installed your Segaboot image to $destination."
    } finally {
        [IO.File]::Delete($staged)
    }
}

function Get-SegabootStatus([string]$Directory) {
    $location = Join-Path $Directory 'segaboot.gcm'
    if (-not (Test-Path -LiteralPath $location)) {
        return [ordered]@{ path = $location; status = 'missing' }
    }
    try {
        if (-not (Test-Path -LiteralPath $location -PathType Leaf)) { throw 'The SegaBoot path must be a file.' }
        Read-Segaboot $location
        return [ordered]@{ path = $location; status = 'ready' }
    } catch {
        return [ordered]@{ path = $location; status = 'invalid'; error = $_.Exception.GetBaseException().Message }
    }
}

if ($Image) {
    if (-not (Test-Path -LiteralPath $Image -PathType Leaf)) {
        throw "Arcade disc image not found: $Image"
    }
    $file = Get-Item -LiteralPath $Image -Force
    $id = Read-ArcadeDiscId $file
    $entry = $games.Values | Where-Object { $_.Id -eq $id } | Select-Object -First 1
    if (-not $entry) {
        throw "This is not a supported Arcade GP or Arcade GP 2 disc image: $Image"
    }
    if (-not $RomDirectory) { $RomDirectory = $file.DirectoryName }
    $selected = @{ Image = $file; Game = $entry }
} else {
    if (-not $RomDirectory) { $RomDirectory = Get-DefaultRomDirectory }
    if ($List) {
        $library = Get-ArcadeLibrary $RomDirectory
        $entries = foreach ($key in $games.Keys) {
            $entry = $games[$key]
            $paths = @($library.Images[$entry.Id] | Where-Object { $_ } | Sort-Object Name |
                ForEach-Object { $_.FullName })
            [ordered]@{ game = $key; title = $entry.Name; id = $entry.Id; images = $paths }
        }
        [ordered]@{ games = @($entries); issues = @($library.Issues.ToArray()); segaboot = Get-SegabootStatus $RomDirectory } |
            ConvertTo-Json -Depth 5
        return
    }
    $selected = Select-ArcadeImage $RomDirectory $Game
    if (-not $selected) { return }
}

# A path saved with its quotes, or one that no longer exists (Dolphin moved), is said as such: it
# (Only to launch: a listing needs no Dolphin.) It otherwise skipped every other place Dolphin is looked for and ended "set QILIN_ARCADE_DOLPHIN".
if ($DolphinPath) {
    $DolphinPath = $DolphinPath.Trim().Trim('"')
    if ($DolphinPath -and -not (Test-Path -LiteralPath $DolphinPath)) {
        throw "QILIN_ARCADE_DOLPHIN or -DolphinPath names '$DolphinPath', which doesn't exist. Point it at Dolphin 2512-395 or newer, or clear it."
    }
}
if ($DolphinPath -and (Test-Path -LiteralPath $DolphinPath -PathType Container)) {
    $provided = $DolphinPath
    $DolphinPath = Find-DolphinInDirectory $provided
    if (-not $DolphinPath) { throw "Dolphin.exe not found in the selected installation: $provided" }
}
if (-not $DolphinPath) { $DolphinPath = Find-ManagedArcadeDolphin }
if (-not $DolphinPath) {
    $candidates = @(
        if ($env:ProgramFiles) {
            Join-Path $env:ProgramFiles 'Dolphin\Dolphin.exe'
            Join-Path $env:ProgramFiles 'Dolphin Emulator\Dolphin.exe'
        }
    )
    $DolphinPath = $candidates | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
    if (-not $DolphinPath) {
        $DolphinPath = (Get-Command Dolphin.exe -CommandType Application -ErrorAction SilentlyContinue |
            Select-Object -First 1).Source
    }
}
if (-not $DolphinPath -or -not (Test-Path -LiteralPath $DolphinPath -PathType Leaf)) {
    throw 'Dolphin.exe not found. Set QILIN_ARCADE_DOLPHIN to the path of Dolphin 2512-395 or newer: https://dolphin-emu.org/download/'
}

$dolphin = Get-Item -LiteralPath $DolphinPath
# The Triforce's boards need Dolphin 2512-395 or newer. Its version is the executable's product
# version (2512-395; a development build's own number after the dash; the old series' 5.0-21088): an
# older one is named before it starts, rather than leaving a black screen or a board error to
# guess from. A version that can't be read (a build of one's own) is let through.
$said = $false
$dolphinVersion = "$($dolphin.VersionInfo.ProductVersion)".Trim()
$tooOld = $false
if ($dolphinVersion -match '^([0-9]{4})(?:[-.]([0-9]{1,8}))?') {
    $serial = if ($Matches[2]) { [int]$Matches[2] } else { 0 }
    $tooOld = [version]::new([int]$Matches[1], $serial) -lt [version]::new(2512, 395)
} elseif ($dolphinVersion -match '^[1-5]\.[0-9]') {
    $tooOld = $true  # the 5.0 series and before: years older than the Triforce support
}
if ($tooOld) {
    $said = $true
    Write-Warning "Dolphin $dolphinVersion ($($dolphin.FullName)) is older than 2512-395, which Mario Kart Arcade GP needs: it may not start. Newer builds: https://dolphin-emu.org/download/"
}
$dolphinArguments = @('-b', '-e', ('"{0}"' -f $selected.Image.FullName))
if ($DolphinUserDirectory) {
    $userDirectory = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($DolphinUserDirectory)
    # An ending backslash would escape the closing quote in the Windows command line.
    $userDirectoryArgument = $userDirectory.TrimEnd('\')
    if ($userDirectoryArgument.EndsWith(':')) { $userDirectoryArgument += '\.' }
    $dolphinArguments += @('-u', ('"{0}"' -f $userDirectoryArgument))
} else {
    $userDirectory = Get-DolphinUserPath $dolphin
}
Install-Segaboot (Join-Path $RomDirectory 'segaboot.gcm') $userDirectory
$triforce = Join-Path $userDirectory 'Triforce'
if (-not (Test-Path -LiteralPath (Join-Path $triforce 'segaboot.gcm') -PathType Leaf)) { $said = $true }

# Dolphin keeps each cabinet's own settings as backup_<ID>.bin. Without one this is the cabinet's first start,
# and it stops at the camera few players have: what to do is said before the game covers it.
if (-not (Test-Path -LiteralPath (Join-Path $triforce "backup_$($selected.Game.Id).bin"))) {
    $said = $true
    Write-Host @"
This is the first start of $($selected.Game.Name) in this Dolphin profile.
If it stops at CAMERA ERROR, switch the camera off, once:
  1. During the device check press Test (key 1).
  2. Open Enter Game Test > Game Options (Service, key 2, moves; Test chooses).
  3. Set the camera to Off and leave the menus, which saves it.
Playing: 3 coin, Enter start, Left/Right steer, W accelerate, Q brake, X item.
(These are Dolphin's own keys; its Triforce controller settings change them.)
"@
}
# The console the launcher opened closes as soon as Dolphin runs: what was said is read first.
if ($said -and $PauseOnError) { [void](Read-Host 'Press Enter to start the game') }

Write-Host "Starting $($selected.Game.Name) in Dolphin."
Start-Process -FilePath $dolphin.FullName -WorkingDirectory $dolphin.DirectoryName `
    -ArgumentList $dolphinArguments
