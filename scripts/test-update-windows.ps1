# Updates an installed Rill from one version to the next through a local server, as docs/building.md describes. Run it
# after scripts\windows-release.ps1. Needs Python, and OpenSSL 3, which Git for Windows brings. It opens Rill windows
# for a few minutes. It has a profile folder, an update key and an installation folder of its own, and never contacts
# downloads.zainou.com.
#   powershell -ExecutionPolicy Bypass -File scripts\test-update-windows.ps1
$ErrorActionPreference = 'Stop'
Set-Location (Split-Path $PSScriptRoot)
$root = (Get-Location).Path
$tools = if ($env:RILL_WINDOWS_TOOLS) { $env:RILL_WINDOWS_TOOLS } else { "$env:LOCALAPPDATA\rill-windows-tools" }
$build = "$root\build\update-test"
$base = "$root\build\windows\stage"
function Fail([string]$Message) { throw "test-update-windows: $Message" }
function Invoke-Checked([string]$Program) {
    & $Program @args
    if ($LASTEXITCODE) { Fail "$Program failed with exit code $LASTEXITCODE" }
}
if (-not (Test-Path "$base\bin\rill.exe")) { Fail 'run scripts\windows-release.ps1 first' }
$openssl = (Get-Command openssl -ErrorAction SilentlyContinue).Source
if (-not $openssl) { $openssl = "$env:ProgramFiles\Git\usr\bin\openssl.exe" }
if (-not (Test-Path $openssl)) { Fail 'OpenSSL is not installed' }
$python = (Get-Command python -ErrorAction SilentlyContinue).Source      # without Python, a link to the Microsoft Store
if (-not $python -or -not (& $python -c 'print(1)')) { Fail 'Python is not installed' }
. "$PSScriptRoot\windows-compiler.ps1"

$old = '90.0.0'; $new = '90.0.1'; $port = 8197
$name = "Rill update test $([char]0x17D)"        # its letter is outside most code pages
$folder = "$env:LOCALAPPDATA\Programs\$name"
$app = "$folder\app\bin\rill.exe"
$entry = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\$name"
if (Test-Path $folder) { Fail "$folder is left from an earlier test. Uninstall $name in Settings > Apps first" }
$work = Join-Path ([IO.Path]::GetTempPath()) "rill-update-$([guid]::NewGuid())"
$release = "$work\site\rill\v$new"
$file = "Rill-$new-windows-x64.exe"
$library = "$work\library.db"
[void](New-Item -ItemType Directory -Force $build, $release)
$server = $null
$windows = @()
$path = $env:PATH

function Publish([string]$Key) {
    Get-ChildItem $release | Remove-Item
    Copy-Item "$work\$file" $release
    $hash = (Get-FileHash "$release\$file").Hash.ToLower()
    [IO.File]::WriteAllText("$release\SHA256SUMS", "$hash  $file`n")
    Invoke-Checked $openssl pkeyutl -sign -rawin -inkey $Key -in "$release\SHA256SUMS" -out "$release\SHA256SUMS.sig"
}
function Wait-Until([string]$What, [scriptblock]$Condition, [int]$Seconds = 90) {
    for ($end = (Get-Date).AddSeconds($Seconds); (Get-Date) -lt $end; Start-Sleep -Milliseconds 100) { if (& $Condition) { return } }
    if (Test-Path "$work\errors") { Get-Content "$work\errors" | Write-Host }
    Fail "waited in vain: $What"
}
function Get-Version { (& $app --version) -replace '^rill ' }
function Install-Old {
    $setup = Start-Process "$work\Rill-$old-windows-x64.exe" "/S /D=$folder" -Wait -PassThru
    if ($setup.ExitCode -or (Get-Version) -ne $old) { Fail 'cannot install the old version' }
    if (Test-Path "$folder\new") { Fail 'the installer leaves an earlier update' }
    if (-not (Test-Path $shortcut)) { Fail 'the Start menu has no entry' }
    if (Test-Path "$env:LOCALAPPDATA\rill\rill.conf") { Remove-Item "$env:LOCALAPPDATA\rill\rill.conf" }    # in the test's profile
}
function Open-Rill([string]$Database = $library, [string]$Errors = "$work\errors") {
    $process = Start-Process $app "--db `"$Database`"" -PassThru -RedirectStandardError $Errors
    [void]$process.Handle      # so that ExitCode works
    $script:windows += $process
    Wait-Until 'a window' { $process.Refresh(); $process.MainWindowHandle -ne 0 }
    $process
}
function Close-Rill($Process) {
    [void]$Process.CloseMainWindow()
    if (-not $Process.WaitForExit(30000)) { Fail 'Rill did not quit' }
}
function Wait-Ready { Wait-Until 'the new version' { (Test-Path "$folder\new\bin\rill.exe") -and -not (Test-Path "$folder\update\part") } }
function Wait-Updated {
    Wait-Until 'the swap' { (Test-Path "$folder\app") -and -not (Test-Path "$folder\new") -and -not (Test-Path "$folder\old") } 40
    if ((Get-Version) -ne $new) { Fail "the installed version is $(Get-Version)" }
    if ((Get-ItemProperty $entry).DisplayVersion -ne $new) { Fail 'Settings > Apps shows the old version' }
    $files = { param($at) Get-ChildItem $at -Recurse -File | ForEach-Object { $_.FullName.Substring($at.Length) + ' ' + (Get-FileHash $_.FullName).Hash } }
    if (Compare-Object (& $files "$work\stage-$new") (& $files "$folder\app")) { Fail 'the installed files are not those of the new version' }
    if ((Get-Item "$folder\uninstall-rill.exe").VersionInfo.ProductVersion -ne $new) { Fail 'the uninstaller is the old one' }
}

Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class Mouse {
    [DllImport("user32.dll")] static extern IntPtr SetThreadDpiAwarenessContext(IntPtr context);
    [DllImport("user32.dll")] static extern uint GetDpiForWindow(IntPtr window);
    [DllImport("user32.dll")] static extern bool GetClientRect(IntPtr window, int[] sides);
    [DllImport("user32.dll")] static extern bool PostMessage(IntPtr window, uint message, IntPtr keys, IntPtr position);
    // Presses the left button at a place given from the window's right and top edges.
    public static void Press(IntPtr window, int right, int top) {
        SetThreadDpiAwarenessContext(new IntPtr(-4));      // real pixels
        var sides = new int[4];
        GetClientRect(window, sides);
        int dpi = (int)GetDpiForWindow(window);
        var position = new IntPtr((top * dpi / 96) << 16 | (sides[2] - right * dpi / 96));
        PostMessage(window, 0x200, IntPtr.Zero, position);
        PostMessage(window, 0x201, new IntPtr(1), position);
        PostMessage(window, 0x202, IntPtr.Zero, position);
    }
}
'@

$profileNames = 'USERPROFILE', 'APPDATA', 'LOCALAPPDATA', 'TEMP', 'TMP', 'QT_FORCE_STDERR_LOGGING'
$profileBefore = @{}
foreach ($variable in $profileNames) { $profileBefore[$variable] = [Environment]::GetEnvironmentVariable($variable) }
$settings = "$env:LOCALAPPDATA\rill\rill.conf"
$settingsBefore = if (Test-Path $settings) { (Get-FileHash $settings).Hash } else { 'none' }
try {
    Invoke-Checked $openssl genpkey -algorithm ed25519 -out "$work\key.pem"
    Invoke-Checked $openssl genpkey -algorithm ed25519 -out "$work\other.pem"
    Invoke-Checked $openssl pkey -in "$work\key.pem" -pubout -out "$build\key.pem"
    $env:PATH = "$tools\qt\bin;$path"
    foreach ($version in $old, $new) {
        # Runs right after project(), so everything below it sees the other version.
        Set-Content "$build\version.cmake" "set(PROJECT_VERSION $version)"
        Invoke-Checked cmake -S . -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release -DRILL_BUILD_TESTS=OFF -DRILL_UPDATES=ON `
            "-DCMAKE_PREFIX_PATH=$tools\qt" "-DCMAKE_PROJECT_rill_INCLUDE=$build\version.cmake" "-DRILL_UPDATE_KEY_FILE=$build\key.pem" `
            "-DRILL_UPDATE_URL=http://127.0.0.1:$port/rill"
        Invoke-Checked cmake --build $build
        Copy-Item -Recurse $base "$work\stage-$version"
        Copy-Item -Force "$build\rill.exe" "$work\stage-$version\bin"
        Set-Content "$work\stage-$version\only-$version.txt" $version
        Invoke-Checked "$tools\nsis\makensis.exe" /V2 /WX /DCOMPRESSOR=zlib "/DVERSION=$version" "/DSTAGE=$work\stage-$version" `
            "/DOUT=$work\Rill-$version-windows-x64.exe" "$root\data\windows\installer.nsi"
    }
    $env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"      # no Qt
    $server = Start-Process $python "-I `"$root\scripts\update-server.py`" `"$work\site`" $new $port" -PassThru -WindowStyle Hidden `
        -RedirectStandardOutput "$work\port" -RedirectStandardError "$work\requests"

    # Rill's settings and caches go here, and so does the installer's entry in the Start menu.
    $menu = 'AppData\Roaming\Microsoft\Windows\Start Menu\Programs'
    $shortcut = "$work\profile\$menu\$name.lnk"
    foreach ($part in $menu, 'AppData\Local', 'Temp') { [void](New-Item -ItemType Directory "$work\profile\$part") }
    $env:USERPROFILE = "$work\profile"
    $env:APPDATA = "$work\profile\AppData\Roaming"
    $env:LOCALAPPDATA = "$work\profile\AppData\Local"
    $env:TEMP = $env:TMP = "$work\profile\Temp"
    $env:QT_FORCE_STDERR_LOGGING = '1'      # Rill has no console here, and Qt would only tell a debugger

    foreach ($case in 'wrong signature', 'damaged download') {
        Install-Old
        if ($case -eq 'wrong signature') { Publish "$work\other.pem" } else {
            Publish "$work\key.pem"
            Add-Content "$release\$file" 'x'
        }
        $rill = Open-Rill
        Wait-Until 'a refusal' { Select-String -Quiet -SimpleMatch "Cannot install Rill $new" "$work\errors" }
        Close-Rill $rill
        Start-Sleep 1
        if ((Get-Version) -ne $old -or (Test-Path "$folder\new") -or (Test-Path "$folder\update\Rill-setup.exe")) { Fail "not refused: $case" }
        "Refused: $case"
    }

    # An installer of the new version that was killed halfway: Rill does not take what it left for an update.
    Get-ChildItem $release | Remove-Item
    Install-Old
    $setup = Start-Process "$work\$file" "/S /D=$folder" -PassThru
    Wait-Until 'the installer' { @(Get-Item "$folder\*\plugins").Count -gt 1 }
    $setup.Kill()
    $setup.WaitForExit()
    $rill = Open-Rill
    Start-Sleep 5
    Close-Rill $rill
    Start-Sleep 5
    if ((Get-Version) -ne $old) { Fail 'an incomplete version was installed' }
    'Ignored an installer that was killed halfway'

    # Only one setup at a time changes the folder, and only one folder of a name is installed.
    Install-Old
    $setup = Start-Process "$work\$file" "/S /D=$folder" -PassThru
    Wait-Until 'the installer' { Test-Path "$folder\setup" }
    # -Wait returns up to a second late, and the first one would be done by then. ExitCode needs the handle.
    $second = Start-Process "$work\$file" "/S /D=$folder" -PassThru
    [void]$second.Handle
    $removed = Start-Process "$folder\uninstall-rill.exe" "/S _?=$folder" -PassThru
    [void]$removed.Handle
    $second.WaitForExit()
    $removed.WaitForExit()
    if ($setup.HasExited) { Fail 'the first installer ended too soon to test a second one' }
    if ($second.ExitCode -ne 2 -or $removed.ExitCode -ne 2) { Fail 'two setups ran at once' }
    $setup.WaitForExit()
    if ((Get-Version) -ne $new -or (Test-Path "$folder\setup")) { Fail 'a second setup disturbed the first' }
    $elsewhere = "$work\elsewhere\$(Split-Path -Leaf $folder)"
    $second = Start-Process "$work\$file" "/S /D=$elsewhere" -Wait -PassThru
    if ($second.ExitCode -ne 2 -or (Test-Path $elsewhere)) { Fail 'installed a second folder of the same name' }
    'Ran one setup at a time'

    Publish "$work\key.pem"
    Install-Old
    $rill = Open-Rill
    Wait-Ready
    if ((Get-Version) -ne $old) { Fail 'the program changed while it was running' }
    # Another library is open: the update waits for it.
    $other = Open-Rill "$work\other.db" "$work\errors2"
    Close-Rill $rill
    Start-Sleep 5
    if ((Get-Version) -ne $old -or -not (Test-Path "$folder\new")) { Fail 'updated under an open window' }
    Close-Rill $other
    Wait-Updated
    'Updated on quitting, once every window was closed'

    # A version that was ready when Rill crashed is installed later without another download.
    Install-Old
    $rill = Open-Rill
    Wait-Ready
    Start-Sleep 1
    $rill.Kill()
    $rill.WaitForExit()
    $requests = @(Select-String -SimpleMatch "$file " "$work\requests").Count
    $rill = Open-Rill
    Start-Sleep 5
    Close-Rill $rill
    Wait-Updated
    if (@(Select-String -SimpleMatch "$file " "$work\requests").Count -ne $requests) { Fail 'downloaded again after a crash' }
    'Updated after a crash without another download'

    # Restart to update, as someone presses it. Animations would stand still while the screen is locked.
    Install-Old
    Set-Content "$env:LOCALAPPDATA\rill\rill.conf" "[ui]`nreduceMotion=true"
    $rill = Open-Rill
    Wait-Ready
    # The button is 44 from the right in a banner 36 high.
    Wait-Until 'the restart' { [Mouse]::Press($rill.MainWindowHandle, 60, 18); $rill.WaitForExit(1000) } 30
    Wait-Until 'the new window' {
        $script:next = Get-CimInstance Win32_Process -Filter "Name = 'rill.exe'" | Where-Object { $_.ExecutablePath -eq $app } | Select-Object -First 1
        $script:next -and (Get-Process -Id $script:next.ProcessId -ErrorAction SilentlyContinue).MainWindowHandle -ne 0
    }
    if ($script:next.CommandLine -notlike "*--db*library.db*") { Fail "restarted with other arguments: $($script:next.CommandLine)" }
    $rill = Get-Process -Id $script:next.ProcessId
    $script:windows += $rill
    if ((Get-Version) -ne $new) { Fail "restarted into $(Get-Version)" }
    'Restarted into the new version'

    # Uninstalling refuses while Rill is open, and leaves the library.
    $removed = Start-Process "$folder\uninstall-rill.exe" "/S _?=$folder" -Wait -PassThru
    if (-not $removed.ExitCode -or -not (Test-Path $app)) { Fail 'uninstalled an open Rill' }
    Close-Rill $rill
    Wait-Updated
    $removed = Start-Process "$folder\uninstall-rill.exe" "/S _?=$folder" -Wait -PassThru
    if ($removed.ExitCode) { Fail 'cannot uninstall' }
    Remove-Item "$folder\uninstall-rill.exe" -ErrorAction SilentlyContinue
    Remove-Item $folder
    foreach ($left in $shortcut, $entry) { if (Test-Path $left) { Fail "uninstalling leaves $left" } }
    if (-not (Test-Path $library) -or -not (Test-Path "$env:LOCALAPPDATA\rill\rill.conf")) { Fail 'uninstalling removed the library or the settings' }
    'Uninstalled, and the library and settings stayed'
} finally {
    foreach ($variable in $profileNames) { [Environment]::SetEnvironmentVariable($variable, $profileBefore[$variable]) }
    $env:PATH = $path
    foreach ($process in @($windows) + $server) { if ($process -and -not $process.HasExited) { $process.Kill(); $process.WaitForExit() } }
    if (Test-Path "$folder\uninstall-rill.exe") {
        Start-Sleep 2
        Start-Process "$folder\uninstall-rill.exe" '/S' -Wait
    }
    Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
}
if ($settingsBefore -ne $(if (Test-Path $settings) { (Get-FileHash $settings).Hash } else { 'none' })) { Fail 'the test changed your own Rill settings' }
"test-update-windows: updated from $old to $new"
