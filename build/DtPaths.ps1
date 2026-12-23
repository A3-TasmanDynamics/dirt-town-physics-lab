# Where Dirt Town lives on this computer, for the install scripts (dot-source it): the game folder from Steam's library
# list, and the player's profile folder (%APPDATA%\Dirt Town\<Steam account>). DIRT_TOWN_DIR / DIRT_TOWN_PROFILE choose others.
function Find-DirtTownGame {
    if ($env:DIRT_TOWN_DIR) { return $env:DIRT_TOWN_DIR }
    $steam = 'C:\Program Files (x86)\Steam'
    try { $steam = (Get-ItemProperty -Path 'HKCU:\Software\Valve\Steam' -ErrorAction Stop).SteamPath } catch {}
    $libs = @($steam)
    $vdf = Join-Path $steam 'steamapps\libraryfolders.vdf'
    if (Test-Path -LiteralPath $vdf) {
        $libs += [regex]::Matches((Get-Content -LiteralPath $vdf -Raw), '"path"\s+"([^"]+)"') | ForEach-Object { $_.Groups[1].Value -replace '\\\\', '\' }
    }
    foreach ($lib in $libs) {
        $d = Join-Path $lib 'steamapps\common\Dirt Town'
        if (Test-Path -LiteralPath (Join-Path $d 'dirttown.exe')) { return $d }
    }
    throw 'Dirt Town not found in your Steam libraries: pass -GameDir or set DIRT_TOWN_DIR'
}
function Find-DirtTownProfile {
    if ($env:DIRT_TOWN_PROFILE) { return $env:DIRT_TOWN_PROFILE }
    $root = Join-Path $env:APPDATA 'Dirt Town'
    $acct = Get-ChildItem -LiteralPath $root -Directory -ErrorAction SilentlyContinue | Where-Object { $_.Name -match '^\d+$' } |
        Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if (-not $acct) { throw "No profile folder in $root : pass -ProfileDir or set DIRT_TOWN_PROFILE" }
    return $acct.FullName
}
