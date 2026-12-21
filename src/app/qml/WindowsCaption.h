#pragma once

#include <QQuickItem>
#include <QtQml/qqmlregistration.h>

// Keep the QML layout available to the other desktops' profile previews.
class WindowsCaption : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(int buttonWidth READ buttonWidth NOTIFY buttonWidthChanged FINAL)
public:
    int buttonWidth() const { return m_buttonWidth; }
#ifdef Q_OS_WIN
    Q_INVOKABLE bool configure(QQuickItem* search, bool requested, bool dark);
#else
    Q_INVOKABLE bool configure(QQuickItem*, bool requested, bool) { return requested; }
#endif

signals:
    void buttonWidthChanged();

private:
    int m_buttonWidth = 0;
#ifdef Q_OS_WIN
    class Frame;
    Frame* m_frame = nullptr;
#endif
};
