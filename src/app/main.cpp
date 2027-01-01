#include <QCommandLineParser>
#include <QDeadlineTimer>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QOperatingSystemVersion>
#include <QKeyEvent>
#include <QKeySequence>
#include <QNetworkAccessManager>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QStyleHints>
#include <QTemporaryDir>
#include <QTextStream>
#include <QThread>
#include <QTimer>
#include <QtQml>
#include <QtQml/qqmlextensionplugin.h>
#include <optional>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include "OwnConsole.h"
#endif
#include "AppController.h"
#include "FaviconFetcher.h"
#include "LaunchArgument.h"
#include "LibraryPath.h"
#include "cli/Commands.h"
#include "cli/Service.h"
#include "Settings.h"
#include "SingleInstance.h"
#include "Url.h"
#include "Version.h"
#include "reader/OfflineImageCache.h"
#include "reader/ReaderExtractor.h"
#include "Providers.h"
#include "store/Store.h"
#include "sync/SyncEngine.h"
#include "theme/ThemeProvider.h"
#include "update/Updater.h"
#include "reader/WebEngineStart.h"

Q_IMPORT_QML_PLUGIN(RillPlugin)

#ifdef Q_OS_MACOS
void installMacMenu(QQuickWindow* window, bool hasUpdater);
#endif

static int fail(const QString& message) {
    QTextStream(stderr) << "Error: " << message << '\n';
    return 1;
}

// Omarchy's offscreen app preview runs with an isolated store and settings.
// Send normal key events so the preview follows the same focus rules as a user.
static void capturePreview(QQuickWindow* window, const QString& path) {
    const auto size = qEnvironmentVariable("OMARCHY_LOOK_SIZE").split('x');
    if (size.size() == 2) window->resize(size.first().toInt(), size.last().toInt());
    const auto keys = qEnvironmentVariable("OMARCHY_LOOK_KEYS").split(' ', Qt::SkipEmptyParts);
    int delay = 800;
    for (const auto& text : keys) {
        const QKeySequence key(text);
        if (key.isEmpty()) continue;
        QTimer::singleShot(delay, window, [window, combo = key[0]] {
            for (const auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
                QKeyEvent event(type, combo.key(), combo.keyboardModifiers());
                QCoreApplication::sendEvent(window, &event);
            }
        });
        delay += 300;
    }
    const int settle = qEnvironmentVariableIntValue("OMARCHY_LOOK_DELAY_MS");
    QTimer::singleShot(delay + qBound(0, settle, 60000), window, [window, path] {
        QCoreApplication::exit(window->grabWindow().save(path) ? 0 : 1);
    });
}

// A launch from the desktop has no terminal to show why it stopped, so say it in a window. The library is
// closed, so this window has the theme and no AppController.
static int showLibraryError(const QString& path, const QString& reason, rill::Store::OpenError kind) {
    using OpenError = rill::Store::OpenError;
    rill::ThemeProvider theme;
    theme.setFallbackDark(QGuiApplication::styleHints()->colorScheme() != Qt::ColorScheme::Light);
    QObject::connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, &theme,
                     [&theme](Qt::ColorScheme scheme) { theme.setFallbackDark(scheme != Qt::ColorScheme::Light); });
    qmlRegisterSingletonInstance("Rill", 1, 0, "Theme", &theme);
    QQmlApplicationEngine qml;
    qml.setInitialProperties({{"path", QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath())},
                              {"reason", reason},
                              {"kind", kind == OpenError::Newer          ? "newer"
                                       : kind == OpenError::Incompatible ? "incompatible"
                                                                         : "unreadable"}});
    qml.loadFromModule("Rill", "LibraryErrorWindow");
    if (!qml.rootObjects().isEmpty()) QCoreApplication::exec();
    return 2;
}

int main(int argc, char* argv[]) {
    QStringList arguments;
#ifdef Q_OS_WIN
    // Dispatch happens before Qt constructs the application. The CRT's narrow
    // argv loses paths and search terms outside the system code page.
    int count = 0;
    auto** wide = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!wide) return fail("cannot read the command line");
    for (int i = 0; i < count; ++i) arguments << QString::fromWCharArray(wide[i]);
    LocalFree(wide);
#else
    for (int i = 0; i < argc; ++i) arguments << QString::fromLocal8Bit(argv[i]);
#endif
    // Before anything needs a display or the Dock: an update tries the new version this way.
    if (arguments.size() == 2 && arguments[1] == u"--version") {
        QTextStream(stdout) << "rill " << rill::version() << '\n';
        return 0;
    }
    if (isLibraryQuery(arguments)) return runCommand(argc, argv, arguments);
    if (const auto word = unknownCommand(arguments); !word.isEmpty()) {
        QCoreApplication app(argc, argv);
        return rejectUnknownCommand(word);
    }
#ifdef Q_OS_WIN
    leaveOwnConsole();
#endif
#ifdef Q_OS_LINUX
    // Allow imports and command help over SSH without a display server.
    const bool headless = qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM") && qEnvironmentVariableIsEmpty("DISPLAY")
                          && qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY");
    if (headless) qputenv("QT_QPA_PLATFORM", "offscreen");
#endif
    rill::OfflineImageCache::registerScheme();
    rill::startWebEngine();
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
    if (positional.size() + parser.values(importOpt).size() + parser.values(addOpt).size() > 1)
        return fail("provide only one URL or OPML file per launch");
    if (parser.isSet(importOpt) && parser.value(importOpt).isEmpty()) return fail("missing import path");
    if (parser.isSet(dbOpt) && parser.value(dbOpt).isEmpty()) return fail("missing database path");
    if (parser.isSet(socketOpt) && parser.value(socketOpt).isEmpty()) return fail("missing socket path");
    if (parser.isSet(widthOpt) && parser.value(widthOpt).toInt() <= 0) return fail("width must be a positive integer");
    for (const QString& s : {parser.value(importOpt), parser.value(addOpt), positional.value(0)})
        if (s.contains('\n') || s.contains('\r')) return fail("the path or URL must not contain line breaks");   // the instance protocol is line-based

    // Qt has removed its own options by now, including ones the early check cannot know because they
    // depend on the platform (-reverse everywhere, -nograb or -name on X11). A bare word still left as the
    // positional argument is a mistyped command unless it follows "--".
    if (const QStringList remaining = QCoreApplication::arguments(); !positional.isEmpty()) {
        const qsizetype separator = remaining.indexOf(QStringLiteral("--"));
        if ((separator < 0 || separator == remaining.size() - 1) && isBareWord(positional.first()))
            return rejectUnknownCommand(positional.first());
    }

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
        if (launch.kind == LaunchArgument::ImportOpml) importPath = launch.value;
        else if (launch.kind == LaunchArgument::AddUrl) addUrl = launch.value;
        else if (launch.kind == LaunchArgument::Subscribe) subscribeUrl = launch.value;
    }
    if (importPath.contains('\n') || importPath.contains('\r')) return fail("invalid import path");
    const QByteArray message = !importPath.isEmpty()   ? "import " + importPath.toUtf8()
                             : !addUrl.isEmpty()       ? "add " + addUrl.toUtf8()
                             : !subscribeUrl.isEmpty() ? "subscribe " + subscribeUrl.toUtf8()
                                                       : QByteArray("raise");
    if (message.size() > SingleInstance::MaxMessageSize) return fail("the path or URL is too long");

    const QString screenshot = qEnvironmentVariable("OMARCHY_LOOK_SCREENSHOT");
    std::optional<QTemporaryDir> preview;
    if (!screenshot.isEmpty()) {
        preview.emplace();
        if (!preview->isValid()) return fail("cannot create preview directory");
    }
    const QString defaultDb = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/rill.db";
    const QString dbPath = preview ? QStringLiteral(":memory:") : parser.isSet(dbOpt) ? parser.value(dbOpt) : defaultDb;
    const auto selected = preview ? SingleInstance::LibraryTarget{preview->filePath("rill.sock"), {}}
                                  : SingleInstance::targetForDatabase(dbPath, defaultDb, parser.value(socketOpt));
#ifdef Q_OS_WIN
    if (!selected.matchesWindowRequest()) return fail("The library changed while starting the window.");
#endif
    const auto& socketPath = selected.socket;
    if (dbPath == defaultDb) QDir().mkpath(QFileInfo(dbPath).absolutePath());   // for the library's lock too
    SingleInstance instance(selected);   // holds the single-instance and library locks until exit
    const auto libraryFailed = [&](const QString& reason, rill::Store::OpenError kind) {
        if (preview || !importPath.isEmpty()) return 2;   // an import reports to its terminal and ends
#ifdef Q_OS_LINUX
        if (headless) return 2;
#endif
        // Nothing here answers other launches or commands while the window is open: let them reach the
        // library and report the same problem themselves.
        instance.release();
        return showLibraryError(dbPath, reason, kind);
    };
    {
        // A running instance already owns the store: forward the request over its socket instead of
        // opening a second process against the same database file. That may be another socket than ours
        // when it was started with --socket: the library's lock says which. A command-line Rill holds the
        // library only briefly and has no window: wait for it, then start as the primary. It stops
        // listening a moment before it releases the lock, so an unreachable primary may be one leaving.
        const QDeadlineTimer patience(30000);
        QDeadlineTimer reach(5000);
        bool waiting = false;
        for (;;) {
            const auto role = instance.tryListen();
#ifdef Q_OS_WIN
            if (role == SingleInstance::Error) return fail(instance.errorString());
#endif
            QString target = socketPath;
            if (role != SingleInstance::Forward) {
                if (preview || instance.claimLibrary(dbPath, &target)) {
                    if (role == SingleInstance::Error)
                        QTextStream(stderr) << "Warning: running without single-instance support: " << instance.errorString() << '\n';
                    break;
                }
            }
            // A Unix listen error still allows a library-only lock. Only an
            // error after listening succeeded can be a failed library claim.
            // Windows opens the file for the claim, so a denied or busy library stops here.
            if (role == SingleInstance::Primary && target.isEmpty() && !instance.errorString().isEmpty()) {
                const QString reason = instance.errorString();
                fail(reason);
                libraryFailed(reason, rill::Store::OpenError::Unreadable);
                return 1;
            }
            // An owner still starting has not recorded its socket yet.
            const auto delivery = target.isEmpty() ? SingleInstance::Delivery::Failed
                                                   : SingleInstance::forward(target, message, 2000);
            if (delivery == SingleInstance::Delivery::Delivered) return 0;
            // A refused alias directory for an over-long socket path is recorded already: say why.
            const bool ours = target == socketPath;
            if (delivery == SingleInstance::Delivery::Failed && (reach.hasExpired() || (ours && !instance.errorString().isEmpty()))) {
                if (target.isEmpty())   // the library's lock is held, and its holder has not said where it listens
                    return fail("another Rill process holds this library (" + SingleInstance::libraryFiles(dbPath)
                                + ".lock) and cannot be reached");
                return fail("cannot reach the running Rill instance at " + target
                            + (ours && !instance.errorString().isEmpty() ? ": " + instance.errorString() : QString()));
            }
            if (patience.hasExpired()) return fail("a Rill command is still running; try again when it finishes");
            if (delivery == SingleInstance::Delivery::Busy) {
                reach = QDeadlineTimer(5000);   // its exit may come long after this launch started waiting
                if (!std::exchange(waiting, true)) QTextStream(stderr) << "Waiting for a Rill command to finish...\n";
            }
            QThread::msleep(delivery == SingleInstance::Delivery::Busy ? 200 : 50);
        }
    }

#ifdef Q_OS_LINUX
    if (headless && importPath.isEmpty() && !preview)
        return fail("a display or running Rill instance is required");
#endif
    const LibraryPath library(dbPath, &instance);
    if (library.path().isEmpty()) {
        fail(library.errorString());
        libraryFailed(library.errorString(), rill::Store::OpenError::Unreadable);
        return 1;
    }
    rill::Store store;
    QString error;
    if (!store.open(library.path(), &error)) {
        QTextStream(stderr) << "Cannot open database " << dbPath << ": " << error << '\n';
        return libraryFailed(error, store.openError());
    }

    QNetworkAccessManager nam;
    rill::SyncEngine engine(store);
    engine.setProviders(appProviders(store, nam));
    const QString cache = preview ? preview->path() : QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    FaviconFetcher favicons(store, &nam, cache + "/icons");
    QObject::connect(&engine, &rill::SyncEngine::accountFinished, &favicons,
                      [&favicons](qint64 accountId, const QString&) { favicons.fetchMissing(accountId); });
    Settings settings(preview ? preview->filePath("rill.conf") : Settings::defaultPath(), nullptr,
                      QOperatingSystemVersion::currentType() == QOperatingSystemVersion::MacOS
                          ? Settings::ReadingDefaults::Mac : Settings::ReadingDefaults::Editorial);
    rill::ThemeProvider theme;
    theme.setFallbackDark(app.styleHints()->colorScheme() != Qt::ColorScheme::Light);
    // Without an Omarchy theme (macOS, other desktops) the palette follows the system appearance live.
    QObject::connect(app.styleHints(), &QStyleHints::colorSchemeChanged, &theme,
                     [&theme](Qt::ColorScheme scheme) { theme.setFallbackDark(scheme != Qt::ColorScheme::Light); });
    rill::ReaderExtractor extractor(&nam);
    // Each library keeps its own copies of its saved pages' images.
    const QString ownImages = rill::OfflineImageCache::directoryFor(cache, library.path());
    rill::OfflineImageCache offlineImages(store, &nam, ownImages);
    AppController controller(store, engine, settings, theme, &extractor, &nam);
    controller.ensureDefaultAccounts();
    controller.setOfflineImages(&offlineImages);
    QObject::connect(&controller, &AppController::feedSubscribed, &favicons, &FaviconFetcher::fetchMissing);
    QObject::connect(&controller, &AppController::feedAddressChanged, &favicons, &FaviconFetcher::fetchMissing);

    if (!importPath.isEmpty()) {
        const QString result = controller.importOpml(importPath, false);
        QTextStream(stdout) << result << '\n';
        return result.startsWith("Error") ? 1 : 0;
    }

    QObject::connect(&instance, &SingleInstance::messageReceived, &controller,
                     [&controller](const QByteArray& line) { controller.handleInstanceMessage(QString::fromUtf8(line)); });
    // Command-line write requests use the window's services; the window updates but is raised only by open.
    ScriptService scripts(controller, store, engine, &nam);
    scripts.setHasWindow(true);
    scripts.serve(instance);

#ifdef RILL_UPDATES
    std::unique_ptr<Updater> updater;
    if (auto installer = preview ? nullptr : installerForThisCopy(RILL_UPDATE_KEY)) {
        updater = std::make_unique<Updater>(std::move(installer), QStringLiteral(RILL_UPDATE_URL), rill::version(), settings, nam);
        updater->setBusy([&engine] { return engine.isSyncing(); });
        QObject::connect(&engine, &rill::SyncEngine::syncingChanged, updater.get(), &Updater::resume);
        QStringList again;
        if (parser.isSet(dbOpt)) again << "--db" << QFileInfo(dbPath).absoluteFilePath();
        if (parser.isSet(socketOpt)) again << "--socket" << QFileInfo(socketPath).absoluteFilePath();
        updater->setArguments(again);
        controller.setUpdater(updater.get());
        updater->start();
    }
#endif

    if (!preview) controller.whatsNew()->start(settings);
    if (auto notifier = preview ? nullptr : Notifier::create(QFileInfo(ownImages).fileName()))
        controller.setNotifier(std::move(notifier), [] { return QGuiApplication::focusWindow() != nullptr; });

    qmlRegisterSingletonInstance("Rill", 1, 0, "Theme", &theme);
    qmlRegisterSingletonInstance("Rill", 1, 0, "App", &controller);

    QQmlApplicationEngine qml;
    qml.loadFromModule("Rill", "Main");
    auto* window = qobject_cast<QQuickWindow*>(qml.rootObjects().value(0));
    if (!window) return fail("cannot load the main window");
#ifdef Q_OS_MACOS
    if (QGuiApplication::platformName() == u"cocoa") installMacMenu(window, controller.updates() != nullptr);
#endif
#ifdef Q_OS_WIN
    // Keep the native caption in sync with the reader's theme.
    if (QGuiApplication::platformName() == u"windows") {
        const auto updateCaption = [window, &theme] {
            const BOOL dark = theme.dark();
            DwmSetWindowAttribute(reinterpret_cast<HWND>(window->winId()), DWMWA_USE_IMMERSIVE_DARK_MODE,
                                  &dark, sizeof(dark));
        };
        QObject::connect(&theme, &rill::ThemeProvider::changed, window, updateCaption);
        updateCaption();
    }
#endif
    // Only the window syncs Read Later. Commands leave their changes for it.
    ReadLaterController::Options sync;
    sync.notesFile = cache + "/read-later-sync/" + QFileInfo(ownImages).fileName() + ".json";
    controller.readLater()->start(sync);
    if (parser.isSet(widthOpt)) window->setWidth(parser.value(widthOpt).toInt());

    // An add or subscribe request is handled exactly as if it had been forwarded.
    if (message != "raise")
        QTimer::singleShot(0, &controller, [&controller, line = QString::fromUtf8(message)] { controller.handleInstanceMessage(line); });
    if (preview) capturePreview(window, screenshot);
    else if (settings.refreshIntervalMinutes() > 0)
        QTimer::singleShot(1500, &engine, [&engine, &settings] {
            if (settings.refreshIntervalMinutes() > 0) engine.refreshAll(false);
        });
    return app.exec();
}
