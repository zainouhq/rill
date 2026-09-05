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
#include <QtQml/qqmlextensionplugin.h>
#include <QtWebEngineQuick/qtwebenginequickglobal.h>
#include "AppController.h"
#include "FaviconFetcher.h"
#include "Settings.h"
#include "SingleInstance.h"
#include "Version.h"
#include "reader/ReaderExtractor.h"
#include "sources/FreshRssSource.h"
#include "sources/LocalSource.h"
#include "store/Store.h"
#include "sync/SyncEngine.h"
#include "theme/ThemeProvider.h"

Q_IMPORT_QML_PLUGIN(RillPlugin)

int main(int argc, char* argv[]) {
    QtWebEngineQuick::initialize();
    QGuiApplication app(argc, argv);
    QCoreApplication::setApplicationName("rill");
    QCoreApplication::setApplicationVersion(rill::version());
    QGuiApplication::setDesktopFileName("rill");

    QCommandLineParser parser;
    parser.setApplicationDescription("Rill RSS reader");
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption dbOpt("db", "Database file path", "path");
    const QCommandLineOption importOpt("import", "Import an OPML file and exit", "file");
    const QCommandLineOption addOpt("add", "Save a URL to Read Later", "url");
    const QCommandLineOption socketOpt("socket", "Single-instance socket path", "path");
    const QCommandLineOption widthOpt("width", "Initial window width in px (testing aid)", "px");
    parser.addOptions({dbOpt, importOpt, addOpt, socketOpt, widthOpt});
    parser.process(app);

    const QString socketPath = parser.isSet(socketOpt) ? parser.value(socketOpt) : SingleInstance::defaultSocketPath();
    SingleInstance instance(socketPath);
    if (!parser.isSet(importOpt) && !instance.tryListen()) {
        const QByteArray message = parser.isSet(addOpt) ? ("add " + parser.value(addOpt).toUtf8()) : QByteArray("raise");
        return SingleInstance::sendToPrimary(socketPath, message) ? 0 : 1;
    }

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
    engine.setSourceFactory([&nam, &store](const rill::AccountRecord& a, QObject* parent) -> rill::Source* {
        if (a.kind == "local") return new rill::LocalSource(&nam, parent);
        if (a.kind == "freshrss") return new rill::FreshRssSource(&nam, a, store.feeds(a.id), store.folders(a.id), parent);
        return nullptr;
    });
    FaviconFetcher favicons(store, &nam, QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/icons");
    QObject::connect(&engine, &rill::SyncEngine::accountFinished, &favicons,
                      [&favicons](qint64 accountId, const QString&) { favicons.fetchMissing(accountId); });
    Settings settings(Settings::defaultPath());
    rill::ThemeProvider theme;
    theme.setFallbackDark(app.styleHints()->colorScheme() != Qt::ColorScheme::Light);
    rill::ReaderExtractor extractor(&nam);
    AppController controller(store, engine, settings, theme, &extractor, &nam);
    controller.ensureDefaultAccounts();

    if (parser.isSet(importOpt)) {
        const QString message = controller.importOpml(parser.value(importOpt));
        QTextStream(stdout) << message << '\n';
        return message.startsWith("Error") ? 1 : 0;
    }

    QObject::connect(&instance, &SingleInstance::messageReceived, &controller,
                     [&controller](const QByteArray& line) { controller.handleInstanceMessage(QString::fromUtf8(line)); });

    qmlRegisterSingletonInstance("Rill", 1, 0, "Theme", &theme);
    qmlRegisterSingletonInstance("Rill", 1, 0, "App", &controller);

    QQmlApplicationEngine qml;
    qml.loadFromModule("Rill", "Main");
    if (qml.rootObjects().isEmpty()) return 1;
    if (parser.isSet(widthOpt)) qml.rootObjects().first()->setProperty("width", parser.value(widthOpt).toInt());

    if (parser.isSet(addOpt)) QTimer::singleShot(0, &controller, [&controller, url = parser.value(addOpt)] { controller.addReadLater(url); });
    QTimer::singleShot(1500, &engine, [&engine] { engine.refreshAll(false); });
    return app.exec();
}
