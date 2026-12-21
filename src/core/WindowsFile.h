#pragma once
#include <QDir>
#include <QScopeGuard>
#include <qt_windows.h>

namespace rill {

// Hard links share this identity even after a clean close removes the journal.
inline QString windowsFileId(HANDLE file) {
    FILE_ID_INFO info{};
    if (!GetFileInformationByHandleEx(file, FileIdInfo, &info, sizeof info)) return {};
    const QByteArray id(reinterpret_cast<const char*>(info.FileId.Identifier), sizeof info.FileId.Identifier);
    return QString::number(info.VolumeSerialNumber, 16) + '-' + QString::fromLatin1(id.toHex());
}

inline QString windowsFileId(const QString& path) {
    const auto native = QDir::toNativeSeparators(path);
    HANDLE file = CreateFileW(qUtf16Printable(native), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    const auto close = qScopeGuard([&] { CloseHandle(file); });
    return windowsFileId(file);
}

}
