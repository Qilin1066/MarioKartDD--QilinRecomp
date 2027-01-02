$ErrorActionPreference = 'Stop'
$tools = Split-Path -Parent $PSScriptRoot
$project = Split-Path -Parent $tools
$launcher = Join-Path $tools 'play-arcade.ps1'
$root = Join-Path ([IO.Path]::GetTempPath()) ("qilin arcade test " + [Guid]::NewGuid())
$roms = Join-Path $root 'Arcade ROMs'
$profile = Join-Path $root 'Dolphin profile'
$dolphin = Join-Path $root 'Test Dolphin.exe'
$source = Join-Path $roms 'segaboot.gcm'
$destination = Join-Path $profile 'Triforce\segaboot.gcm'
$launches = [Collections.Generic.List[object]]::new()
$replies = [Collections.Generic.Queue[string]]::new()

function Start-Process {
    param([string]$FilePath, [string]$WorkingDirectory, [string[]]$ArgumentList)
    $launches.Add(@{
        FilePath = $FilePath
        WorkingDirectory = $WorkingDirectory
        CommandLine = $ArgumentList -join ' '
    })
}

$prompts = [Collections.Generic.List[string]]::new()
function Read-Host {
    param([string]$Prompt)
    $prompts.Add($Prompt)
    if ($replies.Count) { return $replies.Dequeue() }
    $selection
}

function Assert-True([bool]$Condition, [string]$Message) {
    if (-not $Condition) { throw $Message }
}

function New-DiscHeader([string]$Id, [int]$Length) {
    $bytes = [byte[]]::new($Length)
    [Array]::Copy([Text.Encoding]::ASCII.GetBytes($Id), $bytes, 6)
    [Array]::Copy([byte[]]@(0xC2, 0x33, 0x9F, 0x3D), 0, $bytes, 0x1C, 4)
    return ,$bytes
}

function New-ArcadeIso([string]$Id) {
    $bytes = New-DiscHeader $Id 0x70C
    # DOL header at 0x500, one text word at 0x600, and a root file-table entry at 0x700.
    [Array]::Copy([byte[]]@(0, 0, 5, 0, 0, 0, 7, 0, 0, 0, 0, 12), 0, $bytes, 0x420, 12)
    [Array]::Copy([byte[]]@(0, 0, 1, 0), 0, $bytes, 0x500, 4)
    [Array]::Copy([byte[]]@(0x80, 0, 0x31, 0), 0, $bytes, 0x548, 4)
    $bytes[0x593] = 4
    [Array]::Copy([byte[]]@(0x80, 0, 0x31, 0), 0, $bytes, 0x5E0, 4)
    $bytes[0x700] = 1
    $bytes[0x70B] = 1
    return ,$bytes
}

function New-NestedArcadeIso {
    $bytes = [byte[]]::new(0x740)
    $simple = New-ArcadeIso 'GGPE01'
    [Array]::Copy($simple, $bytes, $simple.Length)
    $bytes[0x42B] = 40 # 3 table entries, followed by two terminated names
    $bytes[0x70B] = 3
    $bytes[0x70C] = 1
    $bytes[0x717] = 3
    $bytes[0x71B] = 2
    $bytes[0x71E] = 7
    $bytes[0x71F] = 0x30
    $bytes[0x723] = 1
    $bytes[0x724] = 100
    $bytes[0x726] = 102
    return ,$bytes
}

try {
    $null = [IO.Directory]::CreateDirectory($roms)
    [IO.File]::WriteAllBytes($dolphin, [byte[]]@())
    $images = [ordered]@{
        GGPE01 = 'Synthetic arcade GP game.iso'
        GGPE02 = 'Synthetic arcade GP 2 USA game.iso'
        GGPJ02 = 'Synthetic arcade GP 2 Japan game.GCM'
    }
    foreach ($entry in $images.GetEnumerator()) {
        [IO.File]::WriteAllBytes((Join-Path $roms $entry.Value), (New-ArcadeIso $entry.Key))
    }

    $firmware = New-DiscHeader 'TEST00' (2MB)
    [Array]::Copy([Text.Encoding]::ASCII.GetBytes('SegaBoot'), 0, $firmware, 0x20, 8)
    [IO.File]::WriteAllBytes($source, $firmware)

    $selection = 0
    foreach ($name in $images.Values) {
        $selection++
        & $launcher -RomDirectory $roms -DolphinPath $dolphin -DolphinUserDirectory $profile
        Assert-True ($launches.Count -eq $selection) "Expected exactly one launch for menu choice $selection."
        $run = $launches[$selection - 1]
        $imageArg = [regex]::Escape(('-e "{0}"' -f (Join-Path $roms $name)))
        $profileArg = [regex]::Escape(('-u "{0}"' -f $profile))
        Assert-True ($run.FilePath -ceq $dolphin) 'The launch did not use the selected Dolphin executable.'
        Assert-True ($run.WorkingDirectory -ceq $root) 'The launch did not use the Dolphin installation directory.'
        Assert-True ($run.CommandLine -cmatch "(^| )$imageArg( |$)") "Incorrect ISO argument for menu choice $selection."
        Assert-True ($run.CommandLine -cmatch "(^| )$profileArg( |$)") 'The Dolphin profile argument was missing or unquoted.'
        Assert-True ($run.CommandLine -cmatch '(^| )-b( |$)') 'Dolphin was not launched in batch mode.'

        if ($selection -eq 1) {
            Assert-True (Test-Path -LiteralPath $destination -PathType Leaf) 'Missing staged firmware.'
            Assert-True ((Get-FileHash -LiteralPath $destination).Hash -eq (Get-FileHash -LiteralPath $source).Hash) 'The staged firmware differed from its source.'
            # A later launch must preserve the user's existing file despite local source changes.
            $firmware[-1] = 1
            [IO.File]::WriteAllBytes($source, $firmware)
        }
        Assert-True (([IO.File]::ReadAllBytes($destination))[-1] -eq 0) 'A later launch replaced the installed firmware.'
    }

    $firmware[0x28] = 0x21 # Make the title SegaBoot! instead of the NUL-terminated SegaBoot.
    [IO.File]::WriteAllBytes($source, $firmware)
    $invalidProfile = Join-Path $root 'Invalid firmware profile'
    $rejected = $false
    try {
        & $launcher -Game gp -RomDirectory $roms -DolphinPath $dolphin -DolphinUserDirectory $invalidProfile
    } catch {
        if ($_.Exception.Message -notmatch 'SegaBoot') { throw }
        $rejected = $true
    }
    Assert-True $rejected 'Malformed firmware was accepted.'
    Assert-True ($launches.Count -eq 3) 'Malformed firmware reached the Dolphin launch.'
    $partialFiles = @(Get-ChildItem -LiteralPath $root -File -Recurse |
        Where-Object { $_.FullName.StartsWith("$invalidProfile\", [StringComparison]::OrdinalIgnoreCase) })
    Assert-True ($partialFiles.Count -eq 0) 'Malformed firmware left files in the selected profile.'

    $firmware[0x28] = 0
    [IO.File]::WriteAllBytes($source, $firmware)
    [IO.File]::WriteAllText((Join-Path $root 'portable.txt'), '')
    & $launcher -Game gp -RomDirectory $roms -DolphinPath $dolphin
    Assert-True ($launches.Count -eq 4) 'Portable Dolphin did not launch.'
    Assert-True ($launches[-1].CommandLine -cnotmatch '(^| )-u( |$)') 'The launcher overrode Dolphin portable mode.'
    $portableFirmware = Join-Path $root 'User\Triforce\segaboot.gcm'
    Assert-True ((Get-FileHash -LiteralPath $portableFirmware).Hash -eq (Get-FileHash -LiteralPath $source).Hash) 'Portable Dolphin did not receive the supplied firmware.'

    $chosenIso = Join-Path $roms 'Second copy of GP USA (renamed).iso'
    [IO.File]::WriteAllBytes($chosenIso, (New-ArcadeIso 'GGPE01'))
    $directProfile = Join-Path $root 'Direct image profile'
    & $launcher -Image $chosenIso -DolphinPath $dolphin -DolphinUserDirectory $directProfile
    Assert-True ($launches.Count -eq 5) 'An explicit ISO did not launch when another copy had the same ID.'
    $expectedImageArg = '-e "{0}"' -f $chosenIso
    Assert-True ($launches[-1].CommandLine.Contains($expectedImageArg)) 'The chosen ISO was not passed intact to Dolphin.'
    $directFirmware = Join-Path $directProfile 'Triforce\segaboot.gcm'
    Assert-True (Test-Path -LiteralPath $directFirmware -PathType Leaf) 'A direct ISO did not use Segaboot from the same directory.'

    $wrongIso = Join-Path $roms 'Double Dash.iso'
    [IO.File]::WriteAllBytes($wrongIso, (New-DiscHeader 'GM4E01' 32))
    $rejected = $false
    try {
        & $launcher -Image $wrongIso -DolphinPath $dolphin -DolphinUserDirectory $directProfile
    } catch {
        if ($_.Exception.Message -notmatch 'not a supported Arcade GP') { throw }
        $rejected = $true
    }
    Assert-True ($rejected -and $launches.Count -eq 5) 'An explicitly selected Double Dash ISO was passed to the arcade emulator.'

    # Interactive users can recover from bad input and choose between same-ID images.
    $replies.Enqueue('99')
    $replies.Enqueue('1')
    $replies.Enqueue('1')
    & $launcher -RomDirectory $roms -DolphinPath $dolphin -DolphinUserDirectory $directProfile
    Assert-True ($replies.Count -eq 0) 'The menu did not consume the invalid entry and both choices.'
    Assert-True ($launches.Count -eq 6 -and $launches[-1].CommandLine.Contains($expectedImageArg)) 'The duplicate picker launched the wrong file.'

    $replies.Enqueue('1')
    $replies.Enqueue('')
    & $launcher -RomDirectory $roms -DolphinPath $dolphin -DolphinUserDirectory $directProfile
    Assert-True ($replies.Count -eq 0 -and $launches.Count -eq 6) 'Cancelling the duplicate picker launched Dolphin.'

    $lockedPath = Join-Path $roms 'Image still being copied.iso'
    $lockedFile = [IO.File]::Open($lockedPath, [IO.FileMode]::CreateNew, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
    try {
        $warnings = & $launcher -Game gp2-us -RomDirectory $roms -DolphinPath $dolphin -DolphinUserDirectory $directProfile 3>&1
        Assert-True ($launches.Count -eq 7) 'A locked, unrelated image prevented an arcade game from launching.'
        Assert-True ($warnings -match [regex]::Escape([IO.Path]::GetFileName($lockedPath))) 'The launcher did not identify the unreadable image.'
    } finally {
        $lockedFile.Dispose()
    }

    $truncated = Join-Path $roms 'Truncated GP 2.iso'
    $shortImage = New-ArcadeIso 'GGPE02'
    [IO.File]::WriteAllBytes($truncated, [byte[]]($shortImage[0..0x707]))
    $rejected = $false
    try {
        & $launcher -Image $truncated -DolphinPath $dolphin -DolphinUserDirectory $directProfile
    } catch [IO.InvalidDataException] {
        $rejected = $true
    }
    Assert-True ($rejected -and $launches.Count -eq 7) 'An ISO with a truncated file table reached Dolphin.'
    $warnings = & $launcher -Game gp2-us -RomDirectory $roms -DolphinPath $dolphin -DolphinUserDirectory $directProfile 3>&1
    Assert-True ($launches.Count -eq 8) 'A truncated duplicate prevented a readable ISO from launching.'
    Assert-True ($warnings -match 'Truncated GP 2') 'The launcher did not identify the truncated ISO.'

    # Compressed images, which Dolphin reads itself, and discs in folders of their own.
    $packedRoms = Join-Path $root 'Packed ROMs'
    $packedFolder = Join-Path $packedRoms 'Arcade\GP 2'
    $null = [IO.Directory]::CreateDirectory($packedFolder)
    $disc = New-DiscHeader 'GGPE02' 0x80
    $rvz = [byte[]]::new(0x200)
    [Array]::Copy([byte[]]@(0x52, 0x56, 0x5A, 1), $rvz, 4)
    $rvz[0x32] = 2  # as long as it says: 0x200 bytes
    [Array]::Copy($disc, 0, $rvz, 0x58, $disc.Length)
    $rvzPath = Join-Path $packedFolder 'GP 2.rvz'
    [IO.File]::WriteAllBytes($rvzPath, $rvz)
    $ciso = [byte[]]::new(0x8100)
    [Array]::Copy([Text.Encoding]::ASCII.GetBytes('CISO'), $ciso, 4)
    $ciso[6] = 0x20  # blocks of 2 MiB
    $ciso[8] = 1
    [Array]::Copy((New-DiscHeader 'GGPE01' 0x80), 0, $ciso, 0x8000, 0x80)
    $cisoPath = Join-Path $packedRoms 'GP.ciso'
    [IO.File]::WriteAllBytes($cisoPath, $ciso)
    $packed = & $launcher -List -RomDirectory $packedRoms | ConvertFrom-Json
    Assert-True ($packed.games[1].images -ccontains $rvzPath) 'A compressed image in a folder of its own was not found.'
    Assert-True ($packed.games[0].images -ccontains $cisoPath -and $packed.issues.Count -eq 0) 'A CISO image was not found.'
    $launched = $launches.Count
    $warnings = & $launcher -Image $rvzPath -DolphinPath $dolphin -DolphinUserDirectory (Join-Path $root 'Profile without firmware') 3>&1
    Assert-True ($launches.Count -eq $launched + 1 -and $launches[-1].CommandLine.Contains('-e "{0}"' -f $rvzPath)) 'A compressed image did not launch.'
    Assert-True ($warnings -match 'no segaboot.gcm') 'Missing firmware was not mentioned.'
    $launches.RemoveAt($launches.Count - 1)
    $rvz[0x31] = 1  # says it is 64 KiB longer than it is
    [IO.File]::WriteAllBytes($rvzPath, $rvz)
    $short = (& $launcher -List -RomDirectory $packedRoms | ConvertFrom-Json).issues
    Assert-True ($short.Count -eq 1 -and $short[0].error -like '*cut short*') 'A compressed image cut short was not reported.'

    $unavailableDolphin = Join-Path $root 'Not installed.exe'
    $inventory = & $launcher -List -RomDirectory $roms -DolphinPath $unavailableDolphin | ConvertFrom-Json
    Assert-True ($inventory.games.Count -eq 3 -and $launches.Count -eq 8) 'Listing images required or launched Dolphin.'
    Assert-True ($inventory.games[0].images.Count -eq 2 -and $inventory.games[0].images -contains $chosenIso) 'The inventory omitted a duplicate ISO.'
    Assert-True ($inventory.games[2].images.Count -eq 1 -and $inventory.games[2].images[0] -like '*.GCM') 'The inventory omitted the GCM image.'
    Assert-True ($inventory.issues.Count -eq 1 -and $inventory.issues[0].path -ceq $truncated) 'The inventory did not report the malformed image.'
    Assert-True ($inventory.segaboot.status -ceq 'ready' -and $inventory.segaboot.path -ceq $source) 'The inventory missed valid firmware.'
    $emptyInventory = & $launcher -List -RomDirectory $directProfile -DolphinPath $unavailableDolphin | ConvertFrom-Json
    Assert-True (@($emptyInventory.games | Where-Object { $_.images.Count -ne 0 }).Count -eq 0) 'Unavailable games were not represented as empty image lists.'
    Assert-True ($emptyInventory.segaboot.status -ceq 'missing') 'The inventory missed absent firmware.'
    $invalidSource = Join-Path $directProfile 'segaboot.gcm'
    [IO.File]::WriteAllBytes($invalidSource, [byte[]]@(42))
    $invalidInventory = & $launcher -List -RomDirectory $directProfile | ConvertFrom-Json
    Assert-True ($invalidInventory.segaboot.status -ceq 'invalid' -and $invalidInventory.segaboot.error -like '*2 MiB*') 'The inventory missed invalid firmware.'

    $broken = Join-Path $roms 'Broken arcade metadata.iso'
    foreach ($fixture in @(
        @{ offset = 0x1C; value = 0; reason = 'invalid GameCube disc signature' },
        @{ offset = 0x592; value = 0x10; reason = 'section extends outside' },
        @{ offset = 0x5E3; value = 2; reason = 'entry point is not word-aligned' },
        @{ offset = 0x5E3; value = 0x10; reason = 'entry point is outside' },
        @{ offset = 0x700; value = 0; reason = 'no root directory' },
        @{ offset = 0x707; value = 1; reason = 'no root directory' },
        @{ offset = 0x70B; value = 2; reason = 'entry count exceeds' })) {
        $bytes = New-ArcadeIso 'GGPE01'
        $bytes[$fixture.offset] = $fixture.value
        [IO.File]::WriteAllBytes($broken, $bytes)
        $issue = (& $launcher -List -RomDirectory $roms | ConvertFrom-Json).issues | Where-Object { $_.path -ceq $broken }
        Assert-True ($issue.error -like "*$($fixture.reason)*") "Broken metadata was not identified: $($fixture.reason)"
    }
    [IO.File]::WriteAllBytes($broken, (New-ArcadeIso 'ggpe01'))
    $wrongCase = & $launcher -List -RomDirectory $roms | ConvertFrom-Json
    Assert-True ($wrongCase.games[0].images -cnotcontains $broken) 'A modified lowercase disc ID was accepted.'
    [IO.File]::WriteAllBytes($broken, [Text.Encoding]::ASCII.GetBytes('GGPE01'))
    $shortHeader = (& $launcher -List -RomDirectory $roms | ConvertFrom-Json).issues | Where-Object { $_.path -ceq $broken }
    Assert-True ($shortHeader.error -like '*header is incomplete*') 'A recognized truncated header was silently ignored.'

    [IO.File]::WriteAllBytes($broken, (New-NestedArcadeIso))
    [IO.File]::SetAttributes($broken, [IO.FileAttributes]::Hidden)
    try {
        $nested = & $launcher -List -RomDirectory $roms | ConvertFrom-Json
        Assert-True ($nested.games[0].images -ccontains $broken) 'A valid nested file table or hidden disc was ignored.'
    } finally {
        [IO.File]::SetAttributes($broken, [IO.FileAttributes]::Normal)
    }
    foreach ($fixture in @(
        @{ offset = 0x713; value = 1; reason = 'invalid parent or range' },
        @{ offset = 0x717; value = 4; reason = 'invalid parent or range' },
        @{ offset = 0x718; value = 2; reason = 'invalid type' },
        @{ offset = 0x71B; value = 3; reason = 'empty or unterminated name' },
        @{ offset = 0x727; value = 120; reason = 'empty or unterminated name' },
        @{ offset = 0x723; value = 0x20; reason = 'points outside the image' })) {
        $bytes = New-NestedArcadeIso
        $bytes[$fixture.offset] = $fixture.value
        [IO.File]::WriteAllBytes($broken, $bytes)
        $issue = (& $launcher -List -RomDirectory $roms | ConvertFrom-Json).issues | Where-Object { $_.path -ceq $broken }
        Assert-True ($issue.error -like "*$($fixture.reason)*") "Broken file table was not identified: $($fixture.reason)"
    }
    $bytes = New-NestedArcadeIso
    $bytes[0x428] = 1 # more than 24 MiB even when the image is large enough
    $bytes[0x429] = 0x81
    [IO.File]::WriteAllBytes($broken, $bytes)
    $padding = [IO.File]::OpenWrite($broken)
    try { $padding.SetLength(25MB) } finally { $padding.Dispose() }
    $oversized = (& $launcher -List -RomDirectory $roms | ConvertFrom-Json).issues | Where-Object { $_.path -ceq $broken }
    Assert-True ($oversized.error -like '*exceeds the supported 24 MiB limit*') 'An oversized file table was read.'
    [IO.File]::WriteAllBytes($broken, [Text.Encoding]::ASCII.GetBytes('GGPE01'))

    $brokenFirmware = Join-Path $root 'Broken existing profile'
    $installed = Join-Path $brokenFirmware 'Triforce\segaboot.gcm'
    $null = [IO.Directory]::CreateDirectory((Split-Path -Parent $installed))
    [IO.File]::WriteAllBytes($installed, [byte[]]@(42))
    $failure = $null
    try {
        & $launcher -Game gp2-us -RomDirectory $roms -DolphinPath $dolphin -DolphinUserDirectory $brokenFirmware 3>$null
    } catch { $failure = $_ }
    Assert-True ($failure.Exception.Message -like '*must be a 2 MiB SegaBoot image*' -and $launches.Count -eq 8) 'An invalid installed SegaBoot reached Dolphin.'
    Assert-True (([IO.File]::ReadAllBytes($installed))[0] -eq 42) 'An invalid installed SegaBoot was overwritten.'

    $savedLocalAppData = $env:LOCALAPPDATA
    $savedPrograms = $env:ProgramFiles
    $savedDolphin = $env:QILIN_ARCADE_DOLPHIN
    function Get-Command { [PSCustomObject]@{ Source = $dolphin } }
    try {
        $env:LOCALAPPDATA = $null
        $env:ProgramFiles = $null
        $env:QILIN_ARCADE_DOLPHIN = $null
        & $launcher -Game gp2-us -RomDirectory $roms -DolphinUserDirectory $directProfile 3>$null
        Assert-True ($launches.Count -eq 9 -and $launches[-1].FilePath -ceq $dolphin) 'PATH discovery did not work without the standard directories.'
    } finally {
        $env:LOCALAPPDATA = $savedLocalAppData
        $env:ProgramFiles = $savedPrograms
        $env:QILIN_ARCADE_DOLPHIN = $savedDolphin
        Remove-Item Function:Get-Command
    }

    $cache = Join-Path $root 'Other local appdata'
    $toolsDirectory = Join-Path $cache 'qilin\tools'
    $older = Join-Path $toolsDirectory 'dolphin-arcade-2612-9\Dolphin.exe'
    $newer = Join-Path $toolsDirectory 'dolphin-arcade-2612-100\Dolphin-ARM64\Dolphin.exe'
    $incomplete = Join-Path $toolsDirectory 'dolphin-arcade-2701-7'
    $null = [IO.Directory]::CreateDirectory($incomplete)
    foreach ($fixtureExe in @($older, $newer)) {
        $null = [IO.Directory]::CreateDirectory((Split-Path -Parent $fixtureExe))
        [IO.File]::WriteAllBytes($fixtureExe, [byte[]]@())
    }
    try {
        $env:LOCALAPPDATA = $cache
        $env:QILIN_ARCADE_DOLPHIN = $null
        & $launcher -Game gp2-us -RomDirectory $roms -DolphinUserDirectory $directProfile 3>$null
        Assert-True ($launches[-1].FilePath -ceq $newer) 'The latest complete Dolphin installation was not selected.'
        & $launcher -Game gp2-us -RomDirectory $roms -DolphinPath (Split-Path -Parent $older) -DolphinUserDirectory $directProfile 3>$null
        Assert-True ($launches[-1].FilePath -ceq $older) 'An explicit Dolphin installation folder did not take priority.'
        $selectionError = $null
        try {
            & $launcher -Game gp2-us -RomDirectory $roms -DolphinPath $incomplete -DolphinUserDirectory $directProfile 3>$null
        } catch { $selectionError = $_ }
        Assert-True ($selectionError.Exception.Message -like '*not found in the selected installation*') 'A missing executable in the explicit location was silently substituted.'
    } finally {
        $env:LOCALAPPDATA = $savedLocalAppData
        $env:QILIN_ARCADE_DOLPHIN = $savedDolphin
    }

    # A cabinet's first start tells how to get past the camera; the launcher's console waits until it is read, and
    # neither happens once the cabinet has its settings.
    $newCabinet = Join-Path $root 'New cabinet'
    $prompts.Clear()
    $text = (& $launcher -Game gp2-us -RomDirectory $roms -DolphinPath $dolphin -DolphinUserDirectory $newCabinet -PauseOnError 3>$null 6>&1) -join "`n"
    Assert-True ($text -like '*CAMERA ERROR*Game Options*' -and $prompts.Count -eq 1 -and $prompts[0] -like '*start the game*') 'The first start of a cabinet was not explained.'
    [IO.File]::WriteAllBytes((Join-Path $newCabinet 'Triforce\backup_GGPE02.bin'), [byte[]]@(0))
    $prompts.Clear()
    $text = (& $launcher -Game gp2-us -RomDirectory $roms -DolphinPath $dolphin -DolphinUserDirectory $newCabinet -PauseOnError 3>$null 6>&1) -join "`n"
    Assert-True ($text -notlike '*CAMERA ERROR*' -and -not $prompts.Count) 'A cabinet with its settings was explained again.'
    # A warning waits to be read too: the console closes when Dolphin has started.
    $bare = Join-Path $root 'No firmware'
    $null = [IO.Directory]::CreateDirectory((Join-Path $bare 'Triforce'))
    [IO.File]::WriteAllBytes((Join-Path $bare 'Triforce\backup_GGPE02.bin'), [byte[]]@(0))
    $prompts.Clear()
    & $launcher -Image $rvzPath -RomDirectory $bare -DolphinPath $dolphin -DolphinUserDirectory $bare -PauseOnError 3>$null 6>$null
    Assert-True ($prompts.Count -eq 1) 'The warning about missing firmware went with its console.'

    # Invoke the real batch scripts with short probes in place of the build and Dolphin.
    $fixtureTools = Join-Path $root 'tools'
    $null = [IO.Directory]::CreateDirectory($fixtureTools)
    foreach ($batch in @('Play Double Dash.bat', 'Update Double Dash.bat', 'Play Mario Kart Arcade GP.bat')) {
        [IO.File]::Copy((Join-Path $project $batch), (Join-Path $root $batch))
    }
    [IO.File]::WriteAllLines((Join-Path $fixtureTools 'build-mkdd.ps1'),
        @('param([switch]$Play, [string]$Disc)', 'Write-Output "Double Dash: $Play $Disc"'))
    [IO.File]::WriteAllLines((Join-Path $fixtureTools 'play-arcade.ps1'),
        @('param([string]$Game = "menu", [string]$Image)', 'Write-Output ("Arcade: " + $(if ($Image) { $Image } else { $Game }))'))
    $entryPoint = Join-Path $root 'Play Double Dash.bat'
    $output = & $entryPoint -Disc 'Disc with spaces.ciso'
    Assert-True ($LASTEXITCODE -eq 0 -and $output -ceq 'Double Dash: True Disc with spaces.ciso') 'The existing Double Dash command changed.'
    $output = & $entryPoint -Arcade
    Assert-True ($LASTEXITCODE -eq 0 -and $output -ceq 'Arcade: menu') 'The main launcher did not open the arcade menu.'
    $output = & $entryPoint -Arcade gp2-us
    Assert-True ($LASTEXITCODE -eq 0 -and $output -ceq 'Arcade: gp2-us') 'The main launcher lost the selected arcade game.'
    $output = & $entryPoint -Arcade $chosenIso
    Assert-True ($LASTEXITCODE -eq 0 -and $output -ceq "Arcade: $chosenIso") 'The main launcher lost the direct ISO path.'
    $arcadeEntryPoint = Join-Path $root 'Play Mario Kart Arcade GP.bat'
    $output = & $arcadeEntryPoint $chosenIso
    Assert-True ($LASTEXITCODE -eq 0 -and $output -ceq "Arcade: $chosenIso") 'The arcade launcher lost the drag-and-drop ISO path.'
    $chosenGcm = Join-Path $roms $images.GGPJ02
    $output = & $entryPoint -Arcade $chosenGcm
    Assert-True ($LASTEXITCODE -eq 0 -and $output -ceq "Arcade: $chosenGcm") 'The main launcher lost the direct GCM path.'
    $output = & $arcadeEntryPoint $chosenGcm
    Assert-True ($LASTEXITCODE -eq 0 -and $output -ceq "Arcade: $chosenGcm") 'The arcade launcher lost the drag-and-drop GCM path.'
    [IO.File]::WriteAllText((Join-Path $fixtureTools 'build-mkdd.ps1'), 'exit 7')
    [IO.File]::WriteAllText((Join-Path $fixtureTools 'play-arcade.ps1'), 'exit 8')
    $null = 'yes' | & $entryPoint
    Assert-True ($LASTEXITCODE -eq 7) 'The Double Dash launcher lost the build exit status after displaying its prompt.'
    $null = 'yes' | & (Join-Path $root 'Update Double Dash.bat')
    Assert-True ($LASTEXITCODE -eq 7) 'The update launcher lost the build exit status after displaying its prompt.'
    $null = 'yes' | & $arcadeEntryPoint
    Assert-True ($LASTEXITCODE -eq 8) 'The arcade launcher lost the exit status after displaying its prompt.'
    Write-Host 'Arcade menu selection, direct ISO launch, and firmware staging passed.'
} finally {
    $resolved = Resolve-Path -LiteralPath $root -ErrorAction SilentlyContinue
    if ($resolved -and $resolved.ProviderPath -ceq [IO.Path]::GetFullPath($root)) {
        Remove-Item -LiteralPath $resolved.ProviderPath -Recurse -Force
    }
}
