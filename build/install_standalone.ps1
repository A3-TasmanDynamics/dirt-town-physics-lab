# Install Physics Lab without a Mod Loader, for Dirt Town 8bc760ee0dcf (public since 2026-12-21): XInput1_4.dll
# (out\standalone, made by codemod\build_standalone.ps1) beside dirttown.exe. The game's SDL loads it when it starts its
# controllers; it passes every XInput call on to Windows' own XInput1_4.dll and draws the panel. Its settings
# (physics_lab.ini) and log (physics_lab.log) appear beside it at the first start. Run it with the game closed.
#   powershell -ExecutionPolicy Bypass -File install_standalone.ps1           install or update
#   powershell -ExecutionPolicy Bypass -File install_standalone.ps1 -Check    say what is where, change nothing
#   powershell -ExecutionPolicy Bypass -File install_standalone.ps1 -Remove   take XInput1_4.dll out of the game folder
param(
    [string]$GameDir = '',
    [switch]$Check,
    [switch]$Remove
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'DtPaths.ps1')
if (-not $GameDir) { $GameDir = Find-DirtTownGame }
$dll = Join-Path $GameDir 'XInput1_4.dll'
$src = Join-Path $PSScriptRoot '..\out\standalone\XInput1_4.dll'

function Test-Ours([string]$path) {           # Physics Lab's XInput1_4.dll names its ini inside
    $bytes = [IO.File]::ReadAllBytes($path)
    return [Text.Encoding]::ASCII.GetString($bytes).Contains('physics_lab.ini')
}
function Show-State {
    if (Test-Path -LiteralPath $dll) {
        $h = (Get-FileHash -LiteralPath $dll -Algorithm SHA256).Hash.Substring(0, 16)
        $who = if (Test-Ours $dll) { "Physics Lab's" } else { 'NOT Physics Lab (another mod or tool)' }
        Write-Host ("  game folder: XInput1_4.dll {0:N0} bytes, sha256 {1}..., {2}" -f (Get-Item -LiteralPath $dll).Length, $h, $who)
    } else {
        Write-Host '  game folder: no XInput1_4.dll'
    }
    foreach ($f in 'physics_lab.ini', 'physics_lab.log') {
        $p = Join-Path $GameDir $f
        if (Test-Path -LiteralPath $p) { Write-Host "  game folder: $f" }
    }
    foreach ($f in 'dxgi.dll', 'winmm.dll', 'version.dll') {    # the other mods' files: never touched here
        $p = Join-Path $GameDir $f
        if (Test-Path -LiteralPath $p) { Write-Host ("  game folder: {0} {1:N0} bytes (left alone)" -f $f, (Get-Item -LiteralPath $p).Length) }
    }
}

Write-Host "Dirt Town: $GameDir"
if ($Check) { Show-State; exit 0 }
if (Get-Process -Name 'dirttown' -ErrorAction SilentlyContinue) {
    Write-Host 'Dirt Town is running: close it first, then run this again.' -ForegroundColor Yellow
    exit 1
}
if (Test-Path -LiteralPath $dll) {
    if (-not (Test-Ours $dll)) {
        Write-Host "An XInput1_4.dll that is not Physics Lab's is in the game folder: it is left as it is, nothing installed." -ForegroundColor Red
        exit 1
    }
}
if ($Remove) {
    if (Test-Path -LiteralPath $dll) { Remove-Item -LiteralPath $dll -Force }
    Write-Host 'Physics Lab (XInput1_4.dll) taken out of the game folder; physics_lab.ini and .log stay.' -ForegroundColor Green
    Show-State
    exit 0
}
if (-not (Test-Path -LiteralPath $src)) { throw "no $src : run codemod\build_standalone.ps1 first" }
Copy-Item -LiteralPath $src -Destination $dll -Force
if ((Get-FileHash -LiteralPath $src).Hash -ne (Get-FileHash -LiteralPath $dll).Hash) { throw 'the copy in the game folder differs from out\standalone' }
Write-Host 'Physics Lab 0.6.0 installed (diff lock: the key of the diff_lock switch of the truck you drive).' -ForegroundColor Green
Show-State
Write-Host 'At the next start physics_lab.log beside the game says: frame hooked ...; get in a machine and press Insert to show the panel (again: next page, then hidden).'
