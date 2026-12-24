#pragma once
#include <cstdio>
#include <initializer_list>
#include <io.h>
#include <windows.h>

// Before 24H2, Windows ignores data/windows/rill.manifest and opens a console for a launch from the Start menu.
inline void leaveOwnConsole() {
    if (DWORD ids[2]; GetConsoleProcessList(ids, 2) != 1) return;
    // This also closes the handles to it. The next files would get their numbers, and then what Rill and the programs
    // that it starts print. Redirected output stays.
    FreeConsole();
    for (FILE* stream : {stdin, stdout, stderr}) {
        if (GetFileType(HANDLE(_get_osfhandle(_fileno(stream)))) != FILE_TYPE_UNKNOWN) continue;
        (void)std::freopen("NUL", stream == stdin ? "r" : "w", stream);
    }
}
