#pragma once
#include <QByteArray>
#include <QtWebEngineQuick/qtwebenginequickglobal.h>

namespace rill {

// Call before constructing the application.
inline void startWebEngine() {
#ifdef Q_OS_MACOS
    // Qt otherwise looks in Chrome's data folder for a component that plays copy-protected video, and macOS warns that
    // Rill tried to access another app's data. Nothing exists at this path.
    if (const auto flags = qgetenv("QTWEBENGINE_CHROMIUM_FLAGS"); !flags.contains("--widevine-path"))
        qputenv("QTWEBENGINE_CHROMIUM_FLAGS", flags + " --widevine-path=/var/empty/libwidevinecdm.dylib");
#endif
    QtWebEngineQuick::initialize();
}

}
