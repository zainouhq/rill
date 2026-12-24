#pragma once
#include <string>
#include <windows.h>

// An installed Rill holds this name while its window is open, so that nothing replaces its folder.
inline std::wstring openMark(std::wstring folder) {
    CharLowerBuffW(folder.data(), DWORD(folder.size()));
    for (wchar_t& c : folder)
        if (c == L'\\') c = L'/';      // a backslash would name another namespace
    return L"Local\\rill open in " + folder;
}

inline bool isOpen(const std::wstring& folder) {
    const HANDLE mark = OpenMutexW(SYNCHRONIZE, FALSE, openMark(folder).c_str());
    if (mark) CloseHandle(mark);
    return mark;
}
