# Builds Physics Lab without a Mod Loader into ..\out\standalone\XInput1_4.dll with Visual Studio's compilers: the panel
# (lab.cpp, physics_lab.c) and standalone.cpp, which loads it in Dirt Town 8bc760ee0dcf as XInput1_4.dll beside
# dirttown.exe, with the game's Dear ImGui (1.92.9 docking, the Mod Loader SDK's imconfig_game.h).
#   powershell -ExecutionPolicy Bypass -File build_standalone.ps1
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$lab = Split-Path $here
$out = Join-Path $lab 'out\standalone'
$sdk = Join-Path $lab 'third_party\DirtTownModLoader_sdk'
$ig = Join-Path $lab 'third_party\imgui-1.92.9-docking'
$cfg = ($sdk -replace '\\', '/') + '/imconfig_game.h'
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
if (-not $vs) { throw 'Visual Studio with C++ tools not found' }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
New-Item -ItemType Directory -Force $out | Out-Null
$obj = Join-Path $env:TEMP 'physics_lab_standalone_build'
$igobj = Join-Path $obj 'imgui'
New-Item -ItemType Directory -Force $igobj | Out-Null
$inc = "/I`"$sdk`" /I`"$ig`" /DIMGUI_USER_CONFIG=`"\`"$cfg\`"`""
$bat = Join-Path $obj 'build.bat'
@"
@set "PATH=${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer;%PATH%"
@call "$vcvars" >nul
cl /nologo /O2 /MT /EHa /std:c++20 /DNDEBUG /W1 $inc /c /Fo"$igobj\\" "$ig\imgui.cpp" "$ig\imgui_draw.cpp" "$ig\imgui_tables.cpp" "$ig\imgui_widgets.cpp" || exit /b 1
cl /nologo /O2 /MT /W4 $inc /c /Fo"$obj\\" "$here\physics_lab.c" || exit /b 1
cl /nologo /O2 /MT /EHa /std:c++20 /DNDEBUG /W3 $inc /c /Fo"$obj\\" "$here\lab.cpp" "$here\standalone.cpp" || exit /b 1
link /nologo /DLL /DEF:"$here\xinput1_4.def" /OUT:"$out\XInput1_4.dll" "$obj\standalone.obj" "$obj\physics_lab.obj" "$obj\lab.obj" "$igobj\imgui.obj" "$igobj\imgui_draw.obj" "$igobj\imgui_tables.obj" "$igobj\imgui_widgets.obj" kernel32.lib user32.lib || exit /b 1
"@ | Set-Content -Encoding ascii $bat
cmd /c "`"$bat`""
if ($LASTEXITCODE -ne 0) { throw "build failed ($LASTEXITCODE)" }
Remove-Item (Join-Path $out 'XInput1_4.exp'), (Join-Path $out 'XInput1_4.lib') -ErrorAction SilentlyContinue
Get-ChildItem $out | Format-Table Name, Length, LastWriteTime
