# Puts Qt's own Windows kit for the release build in DIR\qt, and NSIS, which makes the installer, in DIR\nsis:
#   scripts\windows-tools.ps1 DIR
# Keep Qt's version in step with scripts/appimage-builder.Containerfile and scripts/macos-qt.sh. Written for the
# PowerShell 5.1 that comes with Windows.
param([Parameter(Mandatory)][string]$Dir)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$stamp = (Get-FileHash $PSCommandPath).Hash
$stampFile = Join-Path $Dir '.rill-kit'
if ((Test-Path $stampFile) -and (Get-Content $stampFile) -eq $stamp) { return }
if ((Test-Path $Dir) -and -not (Test-Path $stampFile)) { throw "windows-tools: $Dir exists and is not from this script" }

$work = "$Dir.new"
if (Test-Path $work) { Remove-Item -Recurse -Force $work }
[void](New-Item -ItemType Directory "$work\qt")
$tar = "$env:SystemRoot\System32\tar.exe"      # not the one from Git, which cannot read these archives

function Get-Archive([string]$Address, [string]$Hash, [string]$To) {
    & "$env:SystemRoot\System32\curl.exe" -fsSL --retry 3 -o "$work\archive" $Address
    if ($LASTEXITCODE) { throw "windows-tools: cannot download $Address" }
    if ((Get-FileHash "$work\archive").Hash -ne $Hash) { throw "windows-tools: $Address does not match its checksum" }
    & $tar -xf "$work\archive" -C $To
    if ($LASTEXITCODE) { throw "windows-tools: cannot unpack $Address" }
    Remove-Item "$work\archive"
}

$qt = 'https://download.qt.io/online/qtsdkrepository/windows_x86'
$base = "$qt/desktop/qt6_6121/qt6_6121_msvc2022_64/qt.qt6.6121"
$kit = 'win64_msvc2022_64/6.12.1-0-202611180427'
$suffix = '-Windows-Windows_11_24H2-MSVC2022-Windows-Windows_11_24H2-X86_64.7z'
Get-Archive "$base.${kit}qtbase$suffix" 7e96dac9569f350c4e328be9f4a53ed18175ebfeec3e997cdd16832582ceb71e "$work\qt"
Get-Archive "$base.${kit}qtdeclarative$suffix" 00e0c3b59893fdb19379a50d695a795ba0264c5038c99b6f291f5b42752ebbe1 "$work\qt"
Get-Archive "$base.${kit}qtsvg$suffix" a45551f4e5876ad1b2cd8d969967f78f5040f3c31cf9991892a3da130b8ee739 "$work\qt"
Get-Archive "$base.${kit}qttranslations$suffix" 716a4c98a0a9db9f1ef043be44eac7a711e165f19e7b882625ba311617298a3e "$work\qt"
Get-Archive "$base.addons.qtimageformats.${kit}qtimageformats$suffix" 5f757033000aba6f7e60b0886333c2baf8fd81b94be0f4d7bd48e4732b094612 "$work\qt"
Get-Archive "$base.addons.qtpositioning.${kit}qtpositioning$suffix" eb35554aded37863f12d15e382f591cefaee5e6d56fa6e377b9b90b9c87997fe "$work\qt"
Get-Archive "$base.addons.qtwebchannel.${kit}qtwebchannel$suffix" 9c6f579a830adce714e60d888b93619cc1cc0ab5294b88dc9d5d4aa63c126355 "$work\qt"
Get-Archive "$base.addons.qtshadertools.${kit}qtshadertools$suffix" 3786e83a79860aa5974384466d6245e4a14651b0f2bf8ceeef95f48f92e8df27 "$work\qt"
Get-Archive "$qt/extensions/qtwebengine/6121/61401/msvc2022_64/extensions.qtwebengine.6121.61401.win64_msvc2022_64/6.12.1-0-202612090532qtwebengine$suffix" `
    5bcfacaff28fad4475b15fbd03f34ec232ef94c140cb1517f99ffb6563dbcdd7 "$work\qt"
# windeployqt would copy this source of positions, which Rill does not use and which needs a library that is not in the kit.
Remove-Item "$work\qt\plugins\position\qtposition_nmea*"
Remove-Item "$work\qt\lib\cmake\Qt6Positioning\*NmeaPlugin*"

Get-Archive 'https://downloads.sourceforge.net/project/nsis/NSIS%203/3.13/nsis-3.13.zip' `
    ba63dffc4410ee89193e1cb5a41989991bd77c61068da17e3156d136b7b0b3d8 $work
Move-Item "$work\nsis-3.13" "$work\nsis"

Set-Content "$work\.rill-kit" $stamp
if (Test-Path $Dir) { Remove-Item -Recurse -Force $Dir }
Move-Item $work $Dir
