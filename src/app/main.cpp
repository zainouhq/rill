#include <QCommandLineParser>
#include <QDir>
#include <QGuiApplication>
#include <QNetworkAccessManager>
#include <QQmlApplicationEngine>
#include <QStandardPaths>
#include <QStyleHints>
#include <QTextStream>
#include <QTimer>
#include <QtQml>
#include "AppController.h"
#include "Version.h"
#include "sources/LocalSource.h"
#include "store/Store.h"
#include "sync/SyncEngine.h"
#include "theme/ThemeProvider.h"

int main(int argc, char* argv[]) {
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName("rill");
    QCoreApplication::setApplicationName("rill");
    QCoreApplication::setApplicationVersion(rill::version());

    QCommandLineParser parser;
    parser.setApplicationDescription("Rill RSS reader");
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption dbOpt("db", "Database file path", "path");
    const QCommandLineOption importOpt("import", "Import an OPML file and exit", "file");
    parser.addOptions({dbOpt, importOpt});
    parser.process(app);

    QString dbPath = parser.value(dbOpt);
    if (dbPath.isEmpty()) {
        const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        QDir().mkpath(dir);
        dbPath = dir + "/rill.db";
    }

    rill::Store store;
    QString error;
    if (!store.open(dbPath, &error)) {
        QTextStream(stderr) << "Cannot open database " << dbPath << ": " << error << '\n';
        return 2;
    }

    QNetworkAccessManager nam;
    rill::SyncEngine engine(store);
    engine.setSourceFactory([&nam](const rill::AccountRecord& a, QObject* parent) -> rill::Source* {
        if (a.kind == "local") return new rill::LocalSource(&nam, parent);
        return nullptr;
    });

    AppController controller(store, engine);
    controller.ensureDefaultAccounts();

    if (parser.isSet(importOpt)) {
        const QString message = controller.importOpml(parser.value(importOpt));
        QTextStream(stdout) << message << '\n';
        return message.startsWith("Error") ? 1 : 0;
    }

    engine.setIntervalMinutes(15);

    rill::ThemeProvider theme;
    theme.setFallbackDark(app.styleHints()->colorScheme() != Qt::ColorScheme::Light);

    qmlRegisterSingletonInstance("Rill", 1, 0, "Theme", &theme);
    qmlRegisterSingletonInstance("Rill", 1, 0, "App", &controller);

    QQmlApplicationEngine qml;
    qml.loadFromModule("Rill", "Main");
    if (qml.rootObjects().isEmpty()) return 1;

    QTimer::singleShot(1500, &engine, [&engine] { engine.refreshAll(false); });
    return app.exec();
}
