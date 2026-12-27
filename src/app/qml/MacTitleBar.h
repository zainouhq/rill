#pragma once
#include <QWindow>
#include <QtQml/qqmlregistration.h>

class MacTitleBar : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
public:
#ifdef Q_OS_MACOS
    Q_INVOKABLE QString doubleClickAction() const;
    Q_INVOKABLE bool fill(QWindow* window) const;
#else
    // The Mac toolbar can also be previewed on other platforms.
    Q_INVOKABLE QString doubleClickAction() const { return QStringLiteral("Maximize"); }
    Q_INVOKABLE bool fill(QWindow*) const { return false; }
#endif
};
