# Builds the Windows download that a release offers, in build\windows\dist: an installer for 64-bit Windows, with its
# checksum. It tests this build first and the finished installer afterwards.
#   powershell -ExecutionPolicy Bypass -File scripts\windows-release.ps1
# RILL_WINDOWS_TOOLS names another folder for Qt and NSIS than the default one. RILL_WINDOWS_SIGN is a command that
# signs the file whose path follows it, for example a script that calls signtool with a certificate. It cannot contain
# quotes. Without it, the download is not signed, and Windows warns the people who open it. Written for the PowerShell
# 5.1 that comes with Windows.
$ErrorActionPreference = 'Stop'
Set-Location (Split-Path $PSScriptRoot)
$root = (Get-Location).Path
$tools = if ($env:RILL_WINDOWS_TOOLS) { $env:RILL_WINDOWS_TOOLS } else { "$env:LOCALAPPDATA\rill-windows-tools" }
$sign = $env:RILL_WINDOWS_SIGN
$build = "$root\build\windows"
$stage = "$build\stage"
$dist = "$build\dist"
function Fail([string]$Message) { throw "windows-release: $Message" }
function Invoke-Checked([string]$Program) {
    & $Program @args
    if ($LASTEXITCODE) { Fail "$Program failed with exit code $LASTEXITCODE" }
}

if ($sign -like '*"*') { Fail 'RILL_WINDOWS_SIGN contains quotes' }
# Windows shows no windows on a locked screen, and the QML tests would wait for theirs.
function Assert-Unlocked {
    $session = (Get-Process -Id $PID).SessionId
    if (Get-Process LogonUI -ErrorAction SilentlyContinue | Where-Object { $_.SessionId -eq $session }) { Fail 'unlock the screen first' }
}
Assert-Unlocked
# Until this process ends, the screen does not go off and lock because nobody touches the computer.
Add-Type -Namespace Rill -Name Power -MemberDefinition '[DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint state);'
[void][Rill.Power]::SetThreadExecutionState(2147483651)     # continuous, system and display

. "$PSScriptRoot\windows-compiler.ps1"
if (Test-Path $build) { Remove-Item -Recurse -Force $build }
& "$PSScriptRoot\windows-tools.ps1" $tools
$qt = "$tools\qt"
$path = $env:PATH
$env:PATH = "$qt\bin;$path"
Invoke-Checked cmake -S . -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release -DRILL_BUILD_TESTS=ON -DRILL_UPDATES=ON "-DCMAKE_PREFIX_PATH=$qt"
Invoke-Checked cmake --build $build
# The QML tests open windows and take the keyboard, so leave the computer alone meanwhile.
Assert-Unlocked
Invoke-Checked ctest --test-dir $build --output-on-failure --no-tests=error
Invoke-Checked cmake --install $build --prefix $stage
$env:PATH = $path

# Everything Rill needs is in the folder: Qt, its browser engine and the C++ runtime.
foreach ($part in 'bin\rill.exe', 'bin\rill-swap.exe', 'bin\QtWebEngineProcess.exe', 'bin\msvcp140.dll', 'bin\vcruntime140.dll',
        'plugins\platforms\qwindows.dll', 'plugins\sqldrivers\qsqlite.dll', 'plugins\imageformats\qwebp.dll',
        'plugins\imageformats\qsvg.dll', 'plugins\tls\qschannelbackend.dll',
        'share\licenses\rill\LICENSE', 'share\licenses\rill\Readability-LICENSE.md', 'share\licenses\monocypher\LICENSE',
        'share\licenses\qt\NOTICE.txt', 'share\licenses\qt\LICENSE-LGPL-3.txt', 'share\licenses\qt\LICENSE-GPL-3.txt') {
    if (-not (Test-Path "$stage\$part")) { Fail "the build lacks $part" }
}
if (Get-ChildItem $stage -Recurse -Filter 'vc_redist*') { Fail 'the build contains an installer for the C++ runtime' }
$programs = @(Get-ChildItem $stage -Recurse -Include *.exe, *.dll)
foreach ($file in $programs) {
    $needed = & dumpbin /nologo /dependents $file.FullName | ForEach-Object { $_.Trim() } |
        Where-Object { $_ -match '^(Qt6|msvcp|vcruntime|concrt|vccorlib|vcomp).*\.dll$' }
    if ($needed -and $file.Name -eq 'rill-swap.exe') { Fail "rill-swap.exe runs outside this folder, but needs $needed" }
    foreach ($library in $needed) {
        if (-not (Test-Path "$stage\bin\$library")) { Fail "$($file.Name) needs $library, which is not in the build" }
    }
}
if ($programs.Count -lt 50) { Fail "found only $($programs.Count) programs and libraries" }

$cache = Get-Content "$build\CMakeCache.txt"
$version = ($cache -match '^CMAKE_PROJECT_VERSION:STATIC=')[0].Split('=')[1]
$name = "Rill-$version-windows-x64.exe"
[void](New-Item -ItemType Directory $dist)
$options = @("/DVERSION=$version", "/DSTAGE=$stage", "/DOUT=$dist\$name")
if ($sign) {
    foreach ($program in 'rill.exe', 'rill-swap.exe') {
        cmd /c "$sign `"$stage\bin\$program`""
        if ($LASTEXITCODE) { Fail "cannot sign $program" }
    }
    $options += "/DSIGN=$sign"
}
Invoke-Checked "$tools\nsis\makensis.exe" /V2 /WX @options "$root\data\windows\installer.nsi"

# From here on, use the finished installer as someone who downloads it would, but beside any installed Rill. The
# folder's name keeps the two apart.
$name0 = 'Rill release check'
$folder = "$env:LOCALAPPDATA\Programs\$name0"
$shortcut = "$([Environment]::GetFolderPath('Programs'))\$name0.lnk"
$entry = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\$name0"
$library = Join-Path ([IO.Path]::GetTempPath()) "rill-check-$([guid]::NewGuid())"
if (Test-Path $folder) { Fail "$folder is left from an earlier check. Uninstall $name0 in Settings > Apps first" }
$env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"      # no Qt
$userProfile = $env:USERPROFILE
try {
    foreach ($part in 'Roaming', 'Local') { [void](New-Item -ItemType Directory "$library\AppData\$part") }
    # /D= takes the rest of the line as it is, without quotes.
    $setup = Start-Process "$dist\$name" "/S /D=$folder" -Wait -PassThru
    if ($setup.ExitCode) { Fail "the installer failed with exit code $($setup.ExitCode)" }
    $app = "$folder\app\bin\rill.exe"
    $answer = & $app --version
    if ($answer -ne "rill $version") { Fail "the installed Rill says '$answer'" }
    if (-not (Test-Path $shortcut)) { Fail 'the Start menu has no entry' }
    if ((Get-ItemProperty $entry).DisplayVersion -ne $version) { Fail 'Settings > Apps does not show the version' }
    $env:USERPROFILE = $library      # Windows derives the folders for Rill's settings and caches from it
    & $app --db "$library\rill.db" --import "$root\tests\fixtures\opml\nested.opml"
    if ($LASTEXITCODE) { Fail 'the installed Rill cannot import feeds' }
    $feeds = & $app --db "$library\rill.db" feeds --json | ConvertFrom-Json
    if ($LASTEXITCODE -or -not $feeds) { Fail 'the installed Rill does not list its feeds' }
    # How installed copies get this version.
    Copy-Item "$dist\$name" "$library\Rill-setup.exe"
    $setup = Start-Process "$library\Rill-setup.exe" '/S /PREPARE' -Wait -PassThru
    if ($setup.ExitCode -or (& "$library\part\bin\rill.exe" --version) -ne "rill $version" -or -not (Test-Path "$library\part\uninstaller")) { Fail 'the installer cannot prepare an update' }
    if ($sign) {
        foreach ($file in "$dist\$name", $app, "$folder\app\bin\rill-swap.exe", "$folder\uninstall-rill.exe") {
            $status = (Get-AuthenticodeSignature $file).Status
            if ($status -ne 'Valid') { Fail "the signature of $file is not valid: $status" }
        }
    }
} finally {
    $env:PATH = $path
    $env:USERPROFILE = $userProfile
    if (Test-Path "$folder\uninstall-rill.exe") {
        # _?= keeps the uninstaller from continuing in a copy of itself that nothing waits for.
        $removed = Start-Process "$folder\uninstall-rill.exe" "/S _?=$folder" -Wait -PassThru
        if (-not $removed.ExitCode) { Remove-Item "$folder\uninstall-rill.exe" -ErrorAction SilentlyContinue; Remove-Item $folder }
    }
    Remove-Item -Recurse -Force $library
}
foreach ($left in $folder, $shortcut, $entry) { if (Test-Path $left) { Fail "uninstalling leaves $left" } }

$hash = (Get-FileHash "$dist\$name").Hash.ToLower()
[IO.File]::WriteAllText("$dist\SHA256SUMS-windows", "$hash  $name`n")
if (-not $sign) { Write-Warning 'the download is not signed' }
"windows-release: $name, $([math]::Round((Get-Item "$dist\$name").Length / 1MB)) MB"
