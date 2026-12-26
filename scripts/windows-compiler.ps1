# Finds Visual Studio's 64-bit compiler, with its CMake and Ninja, for the script that runs this one with a dot.
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw 'windows-compiler: Visual Studio is not installed' }
$studio = & $vswhere -latest -products * -version '[17,18)' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $studio) { throw 'windows-compiler: Visual Studio 2022 with its C++ tools is not installed' }
cmd /c "`"$studio\Common7\Tools\VsDevCmd.bat`" -arch=x64 -host_arch=x64 -no_logo && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { Set-Item "env:$($Matches[1])" $Matches[2] }
}
foreach ($program in 'cl', 'cmake', 'ninja', 'dumpbin') {
    if (-not (Get-Command $program -ErrorAction SilentlyContinue)) { throw "windows-compiler: $program is not installed" }
}
