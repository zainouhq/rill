// Windows does not replace a program that runs, so this puts the new version in place once Rill has quit:
//   rill-swap PID FOLDER VERSION [--start ARGUMENT...]
// FOLDER holds app, the installed version, and new, the prepared one. They change places by renaming, which either
// happens or does not. PID is the Rill to wait for, or 0. --start opens Rill afterwards, whichever version it is then.
// Exit code: 0 for the new version, 3 if another Rill of this folder is open, 1 if something else is in the way.
// The installer runs it too. It uses neither Qt nor a runtime library, because it runs from another folder than theirs.
#include "OpenMark.h"
#include <filesystem>
#include <string>

namespace fs = std::filesystem;

namespace {
constexpr int Done = 0, Failed = 1, Open = 3;
constexpr ULONGLONG Patience = 15000;     // the browser engine's processes end after Rill, and virus scanners look at new files

bool move(const fs::path& from, const fs::path& to) { return MoveFileExW(from.c_str(), to.c_str(), 0); }

bool isThere(const fs::path& path) {
    std::error_code ignored;
    return fs::exists(path, ignored);
}

// Windows renames a folder whose programs run. They would then find the other version's files.
bool isRunning(const fs::path& folder) {
    for (const wchar_t* name : {L"rill.exe", L"QtWebEngineProcess.exe"}) {
        const HANDLE file = CreateFileW((folder / L"bin" / name).c_str(), GENERIC_WRITE,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        else if (GetLastError() == ERROR_SHARING_VIOLATION) return true;
    }
    return false;
}

void clear(const fs::path& path) {
    std::error_code ignored;
    fs::remove_all(path, ignored);
}

void setVersion(const fs::path& folder, const std::wstring& version) {
    // The entry in Settings > Apps, which the installer named after the folder.
    const std::wstring entry = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\" + folder.filename().wstring();
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, entry.c_str(), 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) return;
    RegSetValueExW(key, L"DisplayVersion", 0, REG_SZ, reinterpret_cast<const BYTE*>(version.c_str()),
                   DWORD((version.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
}

int swap(const fs::path& folder, const std::wstring& version) {
    const fs::path app = folder / L"app", prepared = folder / L"new", old = folder / L"old";
    if (!isThere(prepared / L"bin" / L"rill.exe")) return Failed;
    for (const ULONGLONG end = GetTickCount64() + Patience;; Sleep(200)) {
        if (isOpen(folder.wstring())) return Open;
        if (!isRunning(app) && !isRunning(prepared)) {
            // Without app, an earlier swap was cut off halfway, and old may be the only version there is.
            if (isThere(app)) {
                clear(old);
                move(app, old);
            }
            if (!isThere(app) && move(prepared, app)) break;
            if (!isThere(app)) move(old, app);
        }
        if (GetTickCount64() > end) return Failed;
    }
    setVersion(folder, version);
    clear(old);         // otherwise at the next start
    return Done;
}

// So that the program finds the same argument again.
std::wstring quoted(const std::wstring& argument) {
    std::wstring result = L"\"";
    size_t backslashes = 0;
    for (const wchar_t c : argument) {
        if (c == L'"') result.append(backslashes + 1, L'\\');
        backslashes = c == L'\\' ? backslashes + 1 : 0;
        result += c;
    }
    return result.append(backslashes, L'\\') + L'"';
}
}

int wmain(int argc, wchar_t* argv[]) {
    if (argc < 4) return Failed;
    const fs::path folder = argv[2];
    SetCurrentDirectoryW(folder.c_str());      // the one from Rill may be in app, which could not be renamed then
    if (const DWORD pid = wcstoul(argv[1], nullptr, 10)) {
        if (const HANDLE rill = OpenProcess(SYNCHRONIZE, FALSE, pid)) {
            const DWORD ended = WaitForSingleObject(rill, 120000);
            CloseHandle(rill);
            if (ended != WAIT_OBJECT_0) return Open;
        }
    }
    const int result = swap(folder, argv[3]);
    if (argc < 5 || std::wstring(argv[4]) != L"--start") return result;
    const std::wstring program = (folder / L"app" / L"bin" / L"rill.exe").wstring();
    std::wstring line = quoted(program);
    for (int i = 5; i < argc; ++i) line += L' ' + quoted(argv[i]);
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process;
    if (!CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, FALSE, DETACHED_PROCESS, nullptr, nullptr, &startup, &process))
        return Failed;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return result;
}
