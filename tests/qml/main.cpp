#include <QtQuickTest/quicktest.h>
#include <QQmlEngine>
#include <QtQml/qqmlextensionplugin.h>
#include <QtQml>
#include "theme/ThemeProvider.h"

Q_IMPORT_QML_PLUGIN(RillPlugin)

class Setup : public QObject {
    Q_OBJECT
public slots:
    void qmlEngineAvailable(QQmlEngine*) {
        static rill::ThemeProvider theme(QStringLiteral("/nonexistent-rill-theme-dir"));
        static bool registered = false;
        if (registered) return;
        theme.setFontResolver([](const QString&) { return QStringLiteral("monospace"); });
        qmlRegisterSingletonInstance("Rill", 1, 0, "Theme", &theme);
        registered = true;
    }
};

QUICK_TEST_MAIN_WITH_SETUP(rillqml, Setup)
#include "main.moc"
