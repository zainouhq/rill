#include <QCommandLineParser>
#include <QDir>
#include <QFileInfo>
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
#include "LaunchArgument.h"
#include "Settings.h"
#include "SingleInstance.h"
#include "Url.h"
#include "Version.h"
#include "reader/ReaderExtractor.h"
#include "sources/FreshRssSource.h"
#include "sources/LocalSource.h"
#include "store/Store.h"
#include "sync/SyncEngine.h"
#include "theme/ThemeProvider.h"

Q_IMPORT_QML_PLUGIN(RillPlugin)

static int fail(const QString& message) {
    QTextStream(stderr) << "Error: " << message << '\n';
    return 1;
}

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
    parser.addPositionalArgument("url-or-file",
                                  "An OPML file to import, a web URL to save to Read Later, or a feed:/feed:// link to subscribe to",
                                  "[url|file]");
    parser.process(app);

    const QStringList positional = parser.positionalArguments();
    for (const QString& s : {parser.value(importOpt), parser.value(addOpt), positional.value(0)})
        if (s.contains('\n') || s.contains('\r')) return fail("the path or URL must not contain line breaks");   // the instance protocol is line-based

    // One request per launch: an OPML import, a Read Later URL or a feed subscription.
    QString importPath = parser.value(importOpt), addUrl, subscribeUrl;
    if (!importPath.isEmpty()) importPath = QFileInfo(importPath).absoluteFilePath();   // the primary has its own cwd
    if (parser.isSet(addOpt)) {
        addUrl = rill::normalizeWebUrl(parser.value(addOpt)).toString();
        if (addUrl.isEmpty()) return fail("not a web URL: " + parser.value(addOpt));
    }
    if (!positional.isEmpty()) {
        const LaunchArgument launch = classifyLaunchArgument(positional.first());
        if (launch.kind == LaunchArgument::None) return fail("not an OPML file or web URL: " + positional.first());
        if (launch.kind == LaunchArgument::ImportOpml && importPath.isEmpty()) importPath = launch.value;
        else if (launch.kind == LaunchArgument::AddUrl && addUrl.isEmpty()) addUrl = launch.value;
        else if (launch.kind == LaunchArgument::Subscribe) subscribeUrl = launch.value;
    }
    const QByteArray message = !importPath.isEmpty()   ? "import " + importPath.toUtf8()
                             : !addUrl.isEmpty()       ? "add " + addUrl.toUtf8()
                             : !subscribeUrl.isEmpty() ? "subscribe " + subscribeUrl.toUtf8()
                                                       : QByteArray("raise");
    if (message.size() > SingleInstance::MaxMessageSize) return fail("the path or URL is too long");

    const QString socketPath = parser.isSet(socketOpt) ? parser.value(socketOpt) : SingleInstance::defaultSocketPath();
    SingleInstance instance(socketPath);   // holds the single-instance lock until exit
    switch (instance.tryListen()) {
    case SingleInstance::Primary: break;
    case SingleInstance::Error:
        QTextStream(stderr) << "Warning: running without single-instance support: " << instance.errorString() << '\n';
        break;
    case SingleInstance::Forward:
        // A running instance already owns the store: forward the request over the socket
        // instead of opening a second process against the same database file.
        if (SingleInstance::sendToPrimary(socketPath, message)) return 0;
        return fail("cannot reach the running Rill instance at " + socketPath);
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
    // Without an Omarchy theme (macOS, other desktops) the palette follows the system appearance live.
    QObject::connect(app.styleHints(), &QStyleHints::colorSchemeChanged, &theme,
                     [&theme](Qt::ColorScheme scheme) { theme.setFallbackDark(scheme != Qt::ColorScheme::Light); });
    rill::ReaderExtractor extractor(&nam);
    AppController controller(store, engine, settings, theme, &extractor, &nam);
    controller.ensureDefaultAccounts();

    if (!importPath.isEmpty()) {
        const QString result = controller.importOpml(importPath);
        QTextStream(stdout) << result << '\n';
        return result.startsWith("Error") ? 1 : 0;
    }

    QObject::connect(&instance, &SingleInstance::messageReceived, &controller,
                     [&controller](const QByteArray& line) { controller.handleInstanceMessage(QString::fromUtf8(line)); });

    qmlRegisterSingletonInstance("Rill", 1, 0, "Theme", &theme);
    qmlRegisterSingletonInstance("Rill", 1, 0, "App", &controller);

    QQmlApplicationEngine qml;
    qml.loadFromModule("Rill", "Main");
    if (qml.rootObjects().isEmpty()) return 1;
    if (parser.isSet(widthOpt)) qml.rootObjects().first()->setProperty("width", parser.value(widthOpt).toInt());

    // An add or subscribe request is handled exactly as if it had been forwarded.
    if (message != "raise")
        QTimer::singleShot(0, &controller, [&controller, line = QString::fromUtf8(message)] { controller.handleInstanceMessage(line); });
    QTimer::singleShot(1500, &engine, [&engine] { engine.refreshAll(false); });
    return app.exec();
}
