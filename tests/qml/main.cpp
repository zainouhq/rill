#include "../core/FakeHttpServer.h"
#include "../core/FakeKeyring.h"
#include "../core/FakeWebDav.h"
#include "../core/ReadLaterPeer.h"
#include "../app/FakeLookupImageCache.h"
#include "qml/StoryThumbnail.h"
#include "../app/RecordingNotifier.h"
#include "../AccountFixture.h"
#include <QtQuickTest/quicktest.h>
#include <QGuiApplication>
#include <QBuffer>
#include <QKeyEvent>
#include <QtTest/qtestkeyboard.h>
#include <QWindow>
#include <QQuickWindow>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSysInfo>
#include <QTextStream>
#include <QDesktopServices>
#include <QUrl>
#include <QTimeZone>
#include <QtQml>
#include <QtQml/qqmlextensionplugin.h>
#include <QTcpServer>
#include <QTcpSocket>
#include <QPointer>
#include <algorithm>
#include <utility>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif
#include "store/Store.h"
#include "sync/SyncEngine.h"
#include "theme/ThemeProvider.h"
#include "AppController.h"
#include "Providers.h"
#include "Settings.h"
#include "reader/WebEngineStart.h"

Q_IMPORT_QML_PLUGIN(RillPlugin)

namespace {
// A developer's pasteboard must stay untouched even when a WebEngine link
// requests a background tab or a toolbar button invokes Copy.
class TestController : public AppController {
public:
    using AppController::AppController;
    QStringList copies;
private:
    void copyText(const QString& text) override { copies << text; }
};

// Says where 127.0.0.1 is, so that the test's own server can play a public site or a device at home.
class FakeGuard : public rill::AddressGuard {
public:
    using AddressGuard::AddressGuard;
    QList<QHostAddress> answer;
    int lookups = 0;
protected:
    void lookUp(const QString&, std::function<void(const QList<QHostAddress>&)> done) override {
        ++lookups;
        QTimer::singleShot(0, this, [done, now = answer] { done(now); });
    }
};

// Exercise delayed Reader completion without fetching the seed's example.test URLs.
// A loopback path under /held/ waits until the test releases it, for deterministic ordering.
class LoopbackReader : public rill::ReaderExtractor {
public:
    using ReaderExtractor::ReaderExtractor;
    void extract(const QUrl& url, std::function<void(rill::ExtractResult)> done) override {
        if (url.host() == "127.0.0.1" && url.path().startsWith("/held/")) { m_held.append(std::move(done)); return; }
        ReaderExtractor::extract(url.host() == "127.0.0.1" ? url : QUrl(), std::move(done));
    }
    int held() const { return int(m_held.size()); }
    bool release(bool ok, const QString& html) {
        if (m_held.isEmpty()) return false;
        rill::ExtractResult result;
        result.ok = ok;
        result.contentHtml = html;
        if (!ok) result.error = QStringLiteral("held extraction failed");
        m_held.takeFirst()(result);
        return true;
    }

private:
    QList<std::function<void(rill::ExtractResult)>> m_held;
};

rill::ParsedItem item(const QString& title, qint64 published) {
    rill::ParsedItem i;
    i.guid = "urn:" + title; i.url = "https://example.test/" + title; i.title = title; i.author = "Seed";
    i.summary = title + " summary"; i.contentHtml = "<p>" + title + "</p>";
    i.publishedAt = QDateTime::fromSecsSinceEpoch(published, QTimeZone::UTC);
    return i;
}

// Returns the 5 seeded article ids in a fixed order: Alpha one, Alpha two, Alpha three
// (read), Beta one, Beta two. TestSeed::resetArticles() uses this to restore the exact
// seeded read/starred state before every ArticleList test, since App's models wrap one
// Store shared by the whole test binary and QtQuickTest runs tst_*.qml functions in
// alphabetical order rather than declaration order.
QList<qint64> seed(rill::Store& store) {
    const qint64 local = store.accountByKind("local")->id;
    rill::FolderRecord tech; tech.accountId = local; tech.title = "Tech";
    const qint64 techId = store.upsertFolder(tech);
    rill::FeedRecord alpha; alpha.accountId = local; alpha.folderId = techId; alpha.url = "https://alpha.example/feed"; alpha.title = "Alpha";
    rill::FeedRecord beta; beta.accountId = local; beta.url = "https://beta.example/feed"; beta.title = "Beta";
    const qint64 alphaId = store.upsertFeed(alpha), betaId = store.upsertFeed(beta);
    store.upsertArticles(alphaId, {item("Alpha one", 1700000300), item("Alpha two", 1700000200), item("Alpha three", 1700000100)}, 1700000400);
    store.upsertArticles(betaId, {item("Beta one", 1700000250), item("Beta two", 1700000050)}, 1700000400);
    // Local feeds store `guid`, not `remoteId`, so articleByRemoteId() finds nothing here; the
    // Feed view orders newest first, so the last row is "Alpha three".
    const QList<rill::ArticleRecord> alphaRows = store.articles({rill::ViewKind::Feed, alphaId});
    const QList<rill::ArticleRecord> betaRows = store.articles({rill::ViewKind::Feed, betaId});
    store.setRead(alphaRows.last().id, true);
    return {alphaRows[0].id, alphaRows[1].id, alphaRows[2].id, betaRows[0].id, betaRows[1].id};
}

// The same lead story in each layout. The illustration travels with the HTML even offline.
QString meadowArticle() {
    const QByteArray svg = R"SVG(<svg xmlns="http://www.w3.org/2000/svg" width="960" height="480" viewBox="0 0 960 480">
<defs>
 <linearGradient id="sky" x2="0" y2="1"><stop stop-color="#f6bd72"/><stop offset="1" stop-color="#ffe4a8"/></linearGradient>
 <path id="pine" d="M0 0l-13 34h6l-12 26h9l-15 30h21v14h8V90h21L10 60h9L7 34h6Z"/>
</defs>
<path fill="url(#sky)" d="M0 0h960v480H0z"/>
<circle fill="#ee8147" cx="674" cy="145" r="52"/>
<path fill="#799996" d="M0 162L90 99l123 107 84-78 102 87 101-83 43 29 66-65 121 106 88-76 142 78v276H0Z"/>
<path fill="#fff1cd" d="M247 175l50-47 60 51-45-21-19 7-7-10zM543 161l66-65 68 60-50-24-9 12-20-10z"/>
<path fill="#346b6a" d="M0 110l144 52 140 92 163-26 64 27 121-42 80 13 248-123v377H0Z"/>
<path fill="#77a370" d="M0 256Q188 199 407 277Q575 302 960 206V480H0Z"/>
<path fill="#dfb258" d="M0 317Q370 253 598 330T960 307v173H0Z"/>
<path fill="#fbe8ae" d="M522 271Q298 288 502 314T482 383Q239 410 284 480H624Q391 418 547 391T530 307T522 271Z"/>
<path fill="#3c9091" d="M522 271Q341 288 509 314T496 386Q290 410 329 480H579Q375 418 536 388T527 310T522 271Z"/>
<path fill="#284f45" d="M0 285Q169 281 357 392L227 480H0ZM960 256Q736 324 583 411L736 480h224Z"/>
<g fill="#183c36">
 <use href="#pine" transform="translate(49 125) scale(2.2)"/><use href="#pine" transform="translate(126 196) scale(1.7)"/>
 <use href="#pine" transform="translate(174 243)"/><use href="#pine" transform="translate(768 194) scale(1.6)"/>
 <use href="#pine" transform="translate(854 54) scale(3.2)"/><use href="#pine" transform="translate(942 136) scale(2.7)"/>
 <path d="M0 330Q145 335 292 480H0ZM960 337Q810 332 632 480H960Z"/>
</g></svg>)SVG";
    return QStringLiteral("<img alt=\"A river through a mountain meadow at sunrise\" src=\"data:image/svg+xml;base64,%1\">"
                          "<p>We reached the pass just as the first light came over the ridge. Below us, a silver thread of water "
                          "wound through a field of yellow flowers.</p>"
                          "<p>On the map, the river starts about a mile from here. On foot, it is harder to say where it begins.</p>"
                          "<h2>Following the water</h2><p>We packed a book, two apples and a flask of coffee. There was no reason to hurry.</p>")
        .arg(QString::fromLatin1(svg.toBase64()));
}

qint64 desktopLibrary(rill::Store& store, qint64 now) {
    const struct { int folder; QString feed, title, summary; int minutes; } stories[] = {
        {0, "North Country", "A river in the high meadows", "We reached the pass at first light.", 6},
        {1, "Open Type", "A typeface for train stations", "Letters seen from a moving train.", 30},
        {0, "Bird Notes", "The return of the swallows", "A familiar shape over the farm.", 55},
        {2, "Kernel Log", "Why I keep a tiny home server", "A little box under the stairs.", 65},
        {2, "Studio Radio", "Listening to the city at dawn", "Field recordings from a rooftop.", 90},
        {3, "Offprint", "The last letterpress on the island", "A visit to the print shop.", 121},
        {2, "Plain Text", "Notes on a quieter desktop", "Small changes to my setup.", 130},
        {0, "Trail Atlas", "A pocket guide to the night sky", "Three constellations to find.", 145},
        {1, "Small Objects", "A chair made from a single board", "A simple workshop project.", 180},
        {3, "The Index", "What the card catalogue forgot", "", 200},
        {1, "Soft Edges", "From the first paper sketch to the very last prototype: what we learned from a year of designing a public library", "Making room for everyone.", 240},
        {3, "After Hours", "A walk through a sleeping city with the people who keep its streets and stations running through the night", "", 300},
    };
    rill::AccountRecord account;
    account.kind = "local";
    account.name = "Local";
    // This disposable library lives alongside the harness’s default Local account.
    const auto id = rill::AccountFixture::insert(store, account);
    if (!id) return 0;
    QList<qint64> folders;
    for (const auto& title : {"Field journals", "Design", "Computing", "Culture"}) {
        rill::FolderRecord folder;
        folder.accountId = id;
        folder.title = title;
        folders << store.upsertFolder(folder);
    }
    for (const auto& story : stories) {
        rill::FeedRecord feed;
        feed.accountId = id;
        feed.folderId = folders.at(story.folder);
        feed.title = story.feed;
        feed.url = QStringLiteral("https://desktop.example/feed/%1").arg(story.minutes);
        const auto feedId = store.upsertFeed(feed);
        auto article = item(story.title, now - 60 * story.minutes);
        article.url = QStringLiteral("https://desktop.example/story/%1").arg(story.minutes);
        article.author = "Ada Ellis";
        article.summary = story.summary;
        if (story.minutes == 6) article.contentHtml = meadowArticle();
        if (!store.upsertArticles(feedId, {article}, now).ok) return 0;
    }
    return id;
}

// Test-only helper exposed to QML as the "TestSeed" singleton:
//  - resetArticles() restores the fixed seed's read/starred state before every ArticleList
//    test. App's models wrap one Store shared by the whole test binary, and activating a
//    row permanently marks it read, so without a reset the exact per-test row/count
//    assertions would depend on alphabetical test execution order.
//  - addFeedWithUnread()/removeFeed() give tst_main.qml a feed with many unread articles
//    without disturbing the 5-row seed; removeFeed() cascades to the feed's articles so the store is fully restored after.
//  - addArticle() seeds one article with a chosen body and link for ArticleView tests.
//  - openedUrls()/clearOpenedUrls(): main() routes QDesktopServices::openUrl for http(s) and
//    mailto here, so App.openInBrowser in a test records the URL instead of launching a browser.
//  - servePage()/userAgents()/closedUrl(): a loopback HTTP server, so the article pane's browser
//    view loads real http pages without touching the network.
class TestSeed : public QObject {
    Q_OBJECT
public:
    TestSeed(rill::Store& store, qint64 accountId, const QList<qint64>& seedIds,
             rill::ThemeProvider& theme, const QString& themeDir, LoopbackReader& reader)
        : m_store(store), m_accountId(accountId), m_seedIds(seedIds), m_theme(theme), m_themeDir(themeDir), m_reader(reader) {
        StoryThumbnail::setGuard(&m_guard);
    }

    Q_INVOKABLE bool capture(QQuickWindow* window, const QString& name, const QString& profile) {
        const auto dir = qEnvironmentVariable("RILL_CAPTURE_DIR");
        if (dir.isEmpty()) return true;
        const QDir output(dir);
        if (m_captures.isEmpty() && output.exists("manifest.json")) {
            qWarning() << "Use a fresh capture directory. Found a manifest in" << dir;
            return false;
        }
        // Qt Quick Test's grabImage(item) crops the device image to the logical
        // item bounds on high-DPI screens. Grab just this window, at native scale.
        const QImage image = window->grabWindow();
        const auto scale = window->effectiveDevicePixelRatio();
        const auto file = name + ".png";
        QFile png(output.filePath(file));
        if (image.size() != window->size() * scale || !QDir().mkpath(dir)
            || !png.open(QIODevice::WriteOnly | QIODevice::NewOnly) || !image.save(&png, "PNG") || !png.flush()) return false;
        const QFontInfo font(window->property("font").value<QFont>());
        m_captures.append(QJsonObject{
            {"file", file}, {"profile", profile}, {"theme", m_theme.dark() ? "dark" : "light"},
            {"density", m_controller->settings()->compactList() ? "compact" : "standard"},
            {"textSize", m_theme.textSize()}, {"uiFont", font.family()}, {"scale", scale},
            {"width", window->width()}, {"height", window->height()},
            {"pixelWidth", image.width()}, {"pixelHeight", image.height()}});
        return true;
    }
    bool writeCaptureManifest() const {
        if (m_captures.isEmpty()) return true;
        const auto revision = qEnvironmentVariable("RILL_CAPTURE_REVISION", "unrecorded");
        const QJsonObject run{
            {"revision", revision}, {"os", QSysInfo::prettyProductName()}, {"arch", QSysInfo::currentCpuArchitecture()},
            {"qt", qVersion()}, {"platformPlugin", QGuiApplication::platformName()},
            {"nerdFontFamilies", QFontDatabase::families().filter("Nerd Font", Qt::CaseInsensitive).size()},
            {"captures", m_captures}};
        const auto data = QJsonDocument(run).toJson();
        QSaveFile file(QDir(qEnvironmentVariable("RILL_CAPTURE_DIR")).filePath("manifest.json"));
        return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
    }
#ifdef Q_OS_WIN
    // Probe the actual top-level HWND. These are hit tests, not evidence that
    // Explorer displayed its snap flyout or the desktop received a drag.
    Q_INVOKABLE QVariantMap captionHits(QQuickWindow* window, QPointF search) const {
        const auto hwnd = reinterpret_cast<HWND>(window->winId());
        RECT outer{};
        POINT origin{};
        if (!GetWindowRect(hwnd, &outer) || !ClientToScreen(hwnd, &origin)) return {};
        const auto hit = [hwnd](int x, int y) {
            return int(SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(x, y)));
        };
        // The three native targets are not equal thirds of the DWM bounds.
        // Require a useful width across two rows inside the actual caption.
        const UINT dpi = GetDpiForWindow(hwnd);
        const int top = outer.top + GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi)
                        + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
        const int height = GetSystemMetricsForDpi(SM_CYCAPTION, dpi);
        const int step = MulDiv(2, dpi, 96);
        QHash<int, int> widths;
        for (int offset = 0; offset < MulDiv(180, dpi, 96); offset += step) {
            const int cx = outer.right - offset;
            const int code = hit(cx, top + height / 3);
            if (code == hit(cx, top + 2 * height / 3)) widths[code] += step;
        }
        const int minimum = MulDiv(20, dpi, 96);
        const qreal scale = window->devicePixelRatio();
        const int x = origin.x + qRound(search.x() * scale);
        const int y = origin.y + qRound(search.y() * scale);
        const auto styles = GetWindowLongPtrW(hwnd, GWL_STYLE);
        return {{"systemFrame", (styles & WS_OVERLAPPEDWINDOW) == WS_OVERLAPPEDWINDOW},
                {"standardCaption", origin.y - outer.top >= height},
                {"maximized", IsZoomed(hwnd) != FALSE},
                {"minimize", widths[HTMINBUTTON] >= minimum},
                {"maximize", widths[HTMAXBUTTON] >= minimum},
                {"close", widths[HTCLOSE] >= minimum},
                {"search", hit(x, y) == HTCLIENT},
                {"drag", hit(origin.x + qRound(96 * scale), top + height / 2) == HTCAPTION},
                {"resize", hit(x, outer.top + 1) == HTTOP
                           && hit(outer.right - 1, (outer.top + outer.bottom) / 2) == HTRIGHT
                           && hit(x, outer.bottom - 1) == HTBOTTOM}};
    }
#endif
    // How many pixels of `area` do not have `color` in one picture of the window, taken without waiting for Chromium.
    Q_INVOKABLE int otherPixels(QQuickWindow* window, const QRectF& area, const QColor& color) const {
        const QImage image = window->grabWindow();
        const qreal ratio = image.devicePixelRatio();
        const QRect part = QRectF(area.topLeft() * ratio, area.size() * ratio).toRect().intersected(image.rect());
        if (part.isEmpty()) return -1;
        int count = 0;
        for (int y = part.top(); y <= part.bottom(); ++y)
            for (int x = part.left(); x <= part.right(); ++x) count += image.pixelColor(x, y).rgb() != color.rgb();
        return count;
    }
    // Sample the composited window, including overlapping panes, at a logical position.
    Q_INVOKABLE QColor windowPixel(QQuickWindow* window, const QPointF& point) const {
        const QImage image = window->grabWindow();
        const QPoint pixel = (point * window->effectiveDevicePixelRatio()).toPoint();
        return image.valid(pixel) ? image.pixelColor(pixel) : QColor{};
    }
    // Both Quick Test and the packaged application can subscribe to this same
    // loopback feed. Only the full page contains the text checked after saving.
    Q_INVOKABLE QVariantMap desktopFeed() {
        const auto page = servePage(QStringLiteral("<title>A river in the high meadows</title><article>%1<p>%2</p></article>")
            .arg(meadowArticle(), QStringLiteral("Wildflowers line the banks of the river. ").repeated(8)));
        const auto feed = servePage(QStringLiteral(
            "<rss><channel><title>North Country</title>"
            "<item><title>A river in the high meadows</title><link>%1</link>"
            "<description>We reached the pass at first light.</description><pubDate>Mon, 21 Dec 2026 12:49:00 GMT</pubDate></item>"
            "<item><title>The return of the swallows</title><link>%2</link>"
            "<pubDate>Mon, 21 Dec 2026 12:00:00 GMT</pubDate></item></channel></rss>")
            .arg(page, servePage("Swallows")));
        if (!m_server.isListening()) return {};
        return {{"feed", feed}, {"page", page}};
    }
    // Read the committed library through a new connection and bypass QSettings' shared
    // per-path cache. A new Main window alone still sees the live controller's state.
    Q_INVOKABLE QVariantMap reopenDesktopState(qint64 articleId) const {
        rill::Store reopened;
        QString error;
        if (!reopened.openSnapshot(m_store.databasePath(), &error)) return {{"error", error}};
        const auto article = reopened.article(articleId);
        const auto saved = reopened.articles({rill::ViewKind::ReadLater});
        if (!article || saved.size() != 1) return {};
        const auto feed = reopened.feed(article->feedId);
        QTemporaryDir tmp;
        const auto ini = tmp.filePath("settings.ini");
        const auto original = QFileInfo(m_store.databasePath()).dir().filePath("settings.ini");
        if (!feed || !tmp.isValid() || !QFile::copy(original, ini)) return {};
        Settings settings(ini);
        return {{"subscription", feed->url}, {"read", article->isRead}, {"starred", article->isStarred},
                {"compact", settings.compactList()}, {"savedUrl", saved.first().url}, {"savedBody", saved.first().contentHtml}};
    }
    Q_INVOKABLE qint64 addDesktopLibrary() {
        const QDateTime now(QDate(2026, 12, 21), QTime(12, 55));
        m_controller->setClock([now] { return now; });
        return desktopLibrary(m_store, now.toSecsSinceEpoch());
    }
    Q_INVOKABLE void clearDesktopLibrary(qint64 account, bool fallbackDark) {
        if (account) m_store.removeAccount(account);
        m_controller->setClock([] { return QDateTime::currentDateTime(); });
        QFile::remove(m_themeDir + "/colors.toml");
        QFile::remove(m_themeDir + "/shell.toml");
        m_theme.setFallbackDark(fallbackDark);
        m_theme.reload();
    }
    // Exercise the same directory watcher as an atomic Omarchy theme and shell update.
    Q_INVOKABLE bool writeDesktopTheme(bool dark, int size) {
        const auto write = [this](const QString& name, const QByteArray& data) {
            QSaveFile file(m_themeDir + "/" + name);
            return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
        };
        return write("colors.toml", dark
                     ? "background = \"#0e1416\"\nforeground = \"#dae5e5\"\naccent = \"#efa45a\"\n"
                     : "background = \"#f9f8f2\"\nforeground = \"#263537\"\naccent = \"#894517\"\n")
            && write("shell.toml", "[font]\nbase-size = " + QByteArray::number(size) + "\n");
    }

    Q_INVOKABLE int heldReaders() const { return m_reader.held(); }
    Q_INVOKABLE bool releaseReader(bool ok, const QString& html) { return m_reader.release(ok, html); }

    Q_INVOKABLE bool setTheme(bool dark, int size) {
        QFile file(m_themeDir + "/shell.toml");
        if (!file.open(QIODevice::WriteOnly)) return false;
        file.write("[font]\nbase-size = " + QByteArray::number(size) + "\n");
        file.close();
        m_theme.setFallbackDark(dark);
        m_theme.reload();
        return m_theme.dark() == dark && m_theme.textSize() == size;
    }
    Q_INVOKABLE qint64 wrapFolder(qint64 child, const QString& title) {
        rill::FolderRecord folder; folder.accountId = m_accountId; folder.title = title;
        const auto id = m_store.upsertFolder(folder);
        return m_store.moveFolder(child, id) ? id : 0;
    }
    Q_INVOKABLE void removeFolder(qint64 id) { m_store.removeFolder(id); }
    Q_INVOKABLE qint64 putInFolder(qint64 feedId, const QString& title) {
        auto feed = *m_store.feed(feedId);
        rill::FolderRecord folder; folder.accountId = feed.accountId; folder.title = title;
        feed.folderId = m_store.upsertFolder(folder);
        m_store.upsertFeed(feed);
        return *feed.folderId;
    }
    // Writes `content` to a file in the test's temporary directory and returns its path.
    Q_INVOKABLE QString writeTempFile(const QString& name, const QString& content) {
        QFile file(QDir(m_themeDir).filePath(name));
        if (!QDir().mkpath(QFileInfo(file).absolutePath())) return {};
        if (!file.open(QIODevice::WriteOnly)) return {};
        file.write(content.toUtf8());
        return file.fileName();
    }
    // As a command-line "rill open" request does in the window.
    void setController(TestController* controller) { m_controller = controller; }
    void setNotifier(RecordingNotifier* notifier) { m_notifier = notifier; }
    // As App.notifications says it.
    Q_INVOKABLE void setNotifications(const QString& state) {
        m_notifier->set(Notifier::State(QStringList{"available", "unavailable", "unasked", "refused"}.indexOf(state)));
    }
    Q_INVOKABLE QVariantMap notificationRequests() const { return {{"asked", m_notifier->asked}, {"opened", m_notifier->opened}}; }
    // App.whatsNew as in the first start after an update from `version`.
    Q_INVOKABLE void updateFrom(const QString& version) {
        m_controller->settings()->setLastVersion(version);
        m_controller->whatsNew()->start(*m_controller->settings());
    }
    Q_INVOKABLE QStringList takeCopies() { return std::exchange(m_controller->copies, {}); }
    Q_INVOKABLE bool openArticle(qint64 id, qint64 accountId = 0) { return m_controller && m_controller->openArticle(id, accountId).ok; }

    Q_INVOKABLE qint64 addRemoteAccount(bool markOnScroll = false, bool supported = false,
                                        const QString& kind = {}, const QString& name = {}) {
        rill::AccountRecord account; account.kind = !kind.isEmpty() ? kind : supported ? "freshrss" : "unsupported";
        account.name = name.isEmpty() ? QStringLiteral("Remote") : name;
        account.markReadOnScroll = markOnScroll;
        return rill::AccountFixture::insert(m_store, account);
    }
    Q_INVOKABLE bool hasSavedItems() const { return m_store.hasSavedItems().value_or(true); }
    Q_INVOKABLE void finishFirstSync(qint64 id) { m_store.setAccountSyncResult(id, 1, {}); }
    Q_INVOKABLE void removeAccount(qint64 id) { m_store.removeAccount(id); }
    // A synced category holding one feed, as a FreshRSS listing would create it.
    Q_INVOKABLE qint64 addRemoteCategory(qint64 accountId, const QString& title, bool withFeed = true) {
        rill::FolderRecord folder; folder.accountId = accountId; folder.remoteId = "user/-/label/" + title; folder.title = title;
        const auto id = m_store.upsertFolder(folder);
        if (!withFeed) return id;
        rill::FeedRecord feed; feed.accountId = accountId; feed.folderId = id; feed.remoteId = "feed/1";
        feed.url = QStringLiteral("https://remote.example/feed"); feed.title = QStringLiteral("Remote feed");
        return id && m_store.upsertFeed(feed) ? id : 0;
    }

    // Exercise a real first launch in the shared temporary library. Re-create the
    // seed's IDs for later tests even if an assertion stops a first-launch test.
    Q_INVOKABLE void setSeedSubscriptions(bool present) {
        if (present) {
            m_seedIds = seed(m_store);
            return;
        }
        for (const auto id : std::as_const(m_seedIds)) {
            const auto article = m_store.article(id);
            if (!article) continue;
            const auto feed = m_store.feed(article->feedId);
            m_store.removeFeed(article->feedId);
            if (feed && feed->folderId) m_store.removeFolder(*feed->folderId);
        }
        m_seedIds.clear();
    }
    // Puts the seed's subscriptions back if a test left others: a moved, reordered or renamed
    // row, a fixture feed or folder, a remote account. Every ID may change.
    Q_INVOKABLE void resetSubscriptions() {
        for (const auto& account : m_store.accounts())
            if (account.id != m_accountId && account.kind != "readlater") m_store.removeAccount(account.id);
        if (seedSubscriptionsOnly()) return;
        for (const auto& feed : m_store.feeds(m_accountId)) m_store.removeFeed(feed.id);
        for (const auto& folder : m_store.folders(m_accountId)) m_store.removeFolder(folder.id);
        setSeedSubscriptions(true);
    }
    Q_INVOKABLE void resetArticles() {
        for (int i = 0; i < m_seedIds.size(); ++i) {
            m_store.setStarred(m_seedIds[i], false);
            m_store.setRead(m_seedIds[i], i == 2);   // only "Alpha three" starts read
        }
    }
    Q_INVOKABLE bool setVocabularyUnavailable(bool unavailable) {
        // The next successful search recreates the connection-local FTS vocabulary.
        QSqlQuery q(library());
        return q.exec("DROP TABLE IF EXISTS temp.search_terms")
            && (!unavailable || q.exec("CREATE TEMP TABLE search_terms(unavailable)"));
    }

    Q_INVOKABLE bool seedLargeFeedId() {
        QSqlQuery q(library());
        // Change the key after insertion so later fixtures keep their usual AUTOINCREMENT range.
        q.prepare("INSERT INTO feeds(account_id,url,title) VALUES(?,'https://large.test/feed','Large ID')");
        q.addBindValue(m_accountId);
        if (!q.exec()) return false;
        const auto id = q.lastInsertId();
        q.prepare("UPDATE feeds SET id=9007199254740993 WHERE id=?");
        q.addBindValue(id);
        if (!q.exec() || q.numRowsAffected() != 1) return false;
        emit m_store.feedsChanged();
        return true;
    }
    // Judges a rule by a few long articles. Otherwise that takes a library of a hundred.
    Q_INVOKABLE void setSlowRuleLimit(bool strict) {
        using rill::Store;
        Store::setFilterBudget(strict ? Store::FilterBudget{100'000, 1} : Store::FilterBudget{});
    }
    Q_INVOKABLE void clearHideRules() {
        for (const auto& rule : m_store.filterRules()) m_store.removeFilterRule(rule.id);
    }
    Q_INVOKABLE qint64 addFeedWithUnread(int count, qint64 accountId = 0) {
        rill::FeedRecord f;
        f.accountId = accountId ? accountId : m_accountId;
        f.url = QStringLiteral("https://bulk.example/feed");
        f.title = QStringLiteral("Bulk");
        const qint64 feedId = m_store.upsertFeed(f);
        QList<rill::ParsedItem> items;
        items.reserve(count);
        for (int i = 0; i < count; ++i)
            items << item(QStringLiteral("Bulk %1").arg(i), 1600000000 + i);
        m_store.upsertArticles(feedId, items, 1600001000);
        return feedId;
    }
    // One new article in each, all in one change, as a sync leaves them.
    Q_INVOKABLE void addUnread(const QVariantList& feeds) {
        m_store.beginBulk();
        for (const auto& feed : feeds)
            m_store.upsertArticles(feed.toLongLong(), {item(QStringLiteral("New in %1").arg(feed.toLongLong()), 1600000000)}, 1600001000);
        m_store.endBulk();
    }
    // One unread article newer than `above` and `count` from `below` on, in one update.
    Q_INVOKABLE qint64 addFeedAround(qint64 above, qint64 below, int count) {
        rill::FeedRecord f;
        f.accountId = m_accountId;
        f.url = QStringLiteral("https://around.example/feed");
        f.title = QStringLiteral("Around");
        const qint64 feedId = m_store.upsertFeed(f);
        QList<rill::ParsedItem> items{item(QStringLiteral("Around top"), above + 1)};
        for (int i = 0; i < count; ++i) items << item(QStringLiteral("Around %1").arg(i), below + i);
        m_store.upsertArticles(feedId, items, above + 100);
        return feedId;
    }
    Q_INVOKABLE bool seedLargeArticleId(qint64 feedId, const QString& id) {
        QSqlQuery q(library());
        // Update the title with the key to reindex the FTS row without advancing AUTOINCREMENT.
        q.prepare("UPDATE articles SET id=?, title='Agentic' WHERE feed_id=?");
        q.addBindValue(id.toLongLong());
        q.addBindValue(feedId);
        if (!q.exec() || q.numRowsAffected() != 1) return false;
        emit m_store.articlesChanged({});
        return true;
    }
    Q_INVOKABLE qint64 addCorrectionFeed() {
        const auto feed = addFeedWithUnread(0);
        QList<rill::ParsedItem> articles{item("Agentc", 1600000000)};
        for (int i = 1; i <= 500; ++i)
            articles << item(QStringLiteral("Agentic %1").arg(i), 1600000000 + i);
        m_store.upsertArticles(feed, articles, 1600001000);
        return feed;
    }
    Q_INVOKABLE void repeatExactShortcut() {
        QTest::simulateEvent(QGuiApplication::focusWindow(), true, Qt::Key_E, Qt::ControlModifier, "e", true);
    }
    // Held, by way of the window's shortcuts.
    // The A key, held. In another keyboard layout it types another letter.
    Q_INVOKABLE void repeatA(const QString& letter) {
        QTest::simulateEvent(QGuiApplication::focusWindow(), true, Qt::Key(letter.at(0).toUpper().unicode()), Qt::NoModifier, letter, true);
    }
    Q_INVOKABLE void repeatSpace() {
        QTest::simulateEvent(QGuiApplication::focusWindow(), true, Qt::Key_Space, Qt::NoModifier, " ", true);
    }
    Q_INVOKABLE bool repeatKey(int key) {
        auto* window = QGuiApplication::focusWindow();
        if (!window) return false;
        QKeyEvent event(QEvent::KeyPress, key, Qt::NoModifier, "\r", true);
        return QCoreApplication::sendEvent(window, &event);
    }
    // One event of a trackpad, or of the momentum after it, in the coordinates of the item.
    Q_INVOKABLE void trackpad(QQuickItem* item, qreal x, qreal y, int dx, int dy, int phase) {
        static QPointingDevice pad(QStringLiteral("trackpad"), 77, QInputDevice::DeviceType::TouchPad, QPointingDevice::PointerType::Finger,
                                   QInputDevice::Capability::Position | QInputDevice::Capability::Scroll | QInputDevice::Capability::PixelScroll, 2, 0);
        const QPointF at = item->mapToScene({x, y});
        QWheelEvent event(at, item->window()->mapToGlobal(at), {dx, dy}, {dx * 2, dy * 2}, Qt::NoButton, Qt::NoModifier,
                          Qt::ScrollPhase(phase), false, Qt::MouseEventSynthesizedBySystem, &pad);
        QCoreApplication::sendEvent(item->window(), &event);
    }
    Q_INVOKABLE QString feedTitle(qint64 id) const {
        return m_store.feed(id).value_or(rill::FeedRecord{}).title;
    }
    Q_INVOKABLE qint64 localFeedId(const QString& url) const {
        for (const auto& feed : m_store.feeds(m_accountId))
            if (feed.url == url) return feed.id;
        return 0;
    }
    Q_INVOKABLE void removeFeed(qint64 feedId) { m_store.removeFeed(feedId); }
    // One article with the given body and link in a "Fixture" feed; returns the article id
    // (App.articleDetails(id).feedId is what to pass to removeFeed() afterwards).
    Q_INVOKABLE qint64 addArticle(const QString& title, const QString& html, const QString& url, qint64 published = 1500000000) {
        rill::FeedRecord f;
        f.accountId = m_accountId;
        f.url = m_fixtureFeed;
        f.title = QStringLiteral("Fixture");
        const qint64 feedId = m_store.upsertFeed(f);
        rill::ParsedItem i = item(title, published);
        i.contentHtml = html; i.url = url;
        m_store.upsertArticles(feedId, {i}, 1500000100);
        const QList<rill::ArticleRecord> rows = m_store.articles({rill::ViewKind::Feed, feedId});
        for (const auto& a : rows) if (a.title == title) return a.id;
        return 0;
    }
    // A saved Read Later link with a title. clearReadLater() takes every saved link and tag away again.
    Q_INVOKABLE qint64 saveLink(const QString& url, const QString& title) {
        const auto rl = m_store.accountByKind("readlater");
        const auto feeds = rl ? m_store.feeds(rl->id) : QList<rill::FeedRecord>();
        if (feeds.isEmpty()) return 0;
        const auto id = m_store.saveReadLater(feeds.first().id, url, 1700000500);
        if (id > 0) m_store.setReadLaterContent(id, title, {}, "<p>" + title.toHtmlEscaped() + "</p>");
        return id;
    }
    // A saved link's page extracted again, as saving the link again does.
    Q_INVOKABLE bool setSavedContent(qint64 id, const QString& html) {
        const auto before = m_store.article(id);
        if (!before) return false;
        m_store.setReadLaterContent(id, before->title, {}, html);
        const auto after = m_store.article(id);
        return after && after->contentHtml == html;
    }
    Q_INVOKABLE void clearReadLater() {
        for (const auto& tag : m_store.tags().value_or(QList<rill::TagRecord>())) m_store.removeTag(tag.id);
        QSqlQuery q(library());
        q.exec("DELETE FROM articles WHERE feed_id IN (SELECT f.id FROM feeds f JOIN accounts a ON a.id = f.account_id "
               "WHERE a.kind = 'readlater')");
        emit m_store.articlesChanged({});
    }
    Q_INVOKABLE QStringList openedUrls() const { return m_opened; }
    Q_INVOKABLE void clearOpenedUrls() { m_opened.clear(); }
    // A server of its own for every caller. An account the previous test saved can still send its
    // first sync's requests, which this server would hold and count as pending logins.
    Q_INVOKABLE QString loginServer(bool fresh) {
        m_login = std::make_unique<FakeHttpServer>();
        m_login->holdResponses = true;
        m_login->route(fresh ? "/api/greader.php/accounts/ClientLogin" : "/v1/me", [fresh](const FakeHttpServer::Request& request) {
            const bool valid = fresh ? request.body.contains("Passwd=corrected")
                                     : request.headers.value("x-auth-token") == "corrected";
            FakeHttpServer::Response response;
            response.status = valid ? 200 : 401;
            response.body = valid ? (fresh ? "Auth=token" : R"({"id":7})") : "synthetic-secret";
            return response;
        });
        return m_login->baseUrl();
    }
    Q_INVOKABLE int pendingLogins() const { return m_login->held.size(); }
    Q_INVOKABLE void recordSuccessfulSync(qint64 id) {
        m_store.setAccountSyncResult(id, QDateTime::currentSecsSinceEpoch(), {});
    }
    Q_INVOKABLE void releaseLogins(bool holdNext = false) {
        m_login->holdResponses = holdNext;
        for (auto& answer : std::exchange(m_login->held, {})) answer();
    }
    Q_INVOKABLE qint64 loginId(const QString& kind) const {
        for (const auto& account : m_store.accounts())
            if (account.kind == kind && account.endpoint == m_login->baseUrl()) return account.id;
        return 0;
    }
    // A new, empty WebDAV folder for Read Later sync: {endpoint, username, password}.
    Q_INVOKABLE QVariantMap davServer() {
        m_dav = std::make_unique<FakeWebDav>();
        m_dav->username = "reader";
        m_dav->password = "made-up";
        return {{"endpoint", m_dav->endpoint()}, {"username", m_dav->username}, {"password", QString::fromUtf8(m_dav->password)}};
    }
    Q_INVOKABLE int davRequests() const { return int(m_dav->http.requests.size()); }
    Q_INVOKABLE int davFiles() const { return int(m_dav->nodes.size()) - 1; }
    Q_INVOKABLE void setDavPassword(const QString& password) { m_dav->password = password.toUtf8(); }
    Q_INVOKABLE void setDavOffline(bool offline) {
        m_dav->before = {};
        if (offline) m_dav->before = [](const auto&, const QString&) { FakeHttpServer::Response r; r.drop = true; return std::optional(r); };
    }
    // A page saved on another device, with its title and without its text; returns its id here.
    Q_INVOKABLE qint64 arrivePage(const QString& url, const QString& title) {
        if (!other().save(url, title) || !deliver()) return 0;
        for (const auto& a : m_store.articles({rill::ViewKind::ReadLater})) if (a.guid == url) return a.id;
        return 0;
    }
    // The text of a saved page, as when it was fetched without anyone asking.
    Q_INVOKABLE void storePageText(qint64 id, const QString& html) { m_store.setReadLaterContent(id, {}, {}, html); }
    // Notes another device wrote on a page before it heard that the page was deleted here.
    Q_INVOKABLE bool addRecoveredNotes(const QString& url, const QStringList& notes) {
        const auto id = arrivePage(url, QStringLiteral("Deleted here"));
        if (!id || !m_store.removeSavedItem(id)) return false;
        for (qsizetype i = 0; i < notes.size(); ++i)
            if (!other().highlight(url, QStringLiteral("Passage %1").arg(i + 1), 100 * i, notes.at(i))) return false;
        return deliver();
    }
    // Serves `html` at a new path on 127.0.0.1 and returns its URL.
    Q_INVOKABLE QString servePage(const QString& html) {
        if (!m_server.isListening()) {
            m_server.listen(QHostAddress::LocalHost, 0);
            connect(&m_server, &QTcpServer::newConnection, this, [this] {
                while (QTcpSocket* s = m_server.nextPendingConnection()) {
                    connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
                    connect(s, &QTcpSocket::readyRead, s, [this, s] { respond(s); });
                }
            });
        }
        const QString path = QStringLiteral("/page%1").arg(m_pages.size());
        m_pages.insert(path, html.toUtf8());
        return QStringLiteral("http://127.0.0.1:%1%2").arg(m_server.serverPort()).arg(path);
    }
    // A URL whose response never comes until releaseHung(): an image or frame that keeps the
    // article's load from finishing while its text is already shown.
    Q_INVOKABLE QString hungUrl() {
        const QString page = servePage(QString());
        return page.left(page.lastIndexOf(u'/')) + QStringLiteral("/hung/%1").arg(m_hungCount++);
    }
    // Answers the held requests, and any retry of them, with an image.
    Q_INVOKABLE void releaseHung() {
        m_hungReleased = m_hungCount;
        for (const auto& s : std::exchange(m_hung, {})) if (s) respondGif(s);
    }
    Q_INVOKABLE bool cacheReader(qint64 id, const QString& url, const QString& html) {
        return m_store.setReaderHtml(id, url, html);
    }
    // Speculative connections can arrive without sending an HTTP request. Each call starts a
    // fresh listener, so an earlier test's connection or a pooled socket cannot satisfy it.
    Q_INVOKABLE QString hintUrl() {
        while (QTcpSocket* s = m_hints.nextPendingConnection()) { s->abort(); s->deleteLater(); }
        m_hints.close();
        m_hints.listen(QHostAddress::LocalHost, 0);
        return QStringLiteral("http://127.0.0.1:%1").arg(m_hints.serverPort());
    }
    Q_INVOKABLE bool hintConnected() const { return m_hints.hasPendingConnections(); }
    // Sends every request for YouTube's player here instead. Nothing answers, so none leaves this computer.
    // Chromium reads the flags once, before the first page.
    void catchPlayer() {
        m_player.listen(QHostAddress::LocalHost, 0);
        connect(&m_player, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket* s = m_player.nextPendingConnection()) { ++m_playerRequests; s->abort(); s->deleteLater(); }
        });
        const auto rule = "MAP www.youtube-nocookie.com 127.0.0.1:" + QByteArray::number(m_player.serverPort());
        qputenv("QTWEBENGINE_CHROMIUM_FLAGS", qgetenv("QTWEBENGINE_CHROMIUM_FLAGS") + " \"--host-resolver-rules=" + rule + '"');
    }
    Q_INVOKABLE int playerRequests() const { return m_playerRequests; }
    Q_INVOKABLE QStringList imageRequests() const { return m_images; }
    // Where 127.0.0.1, the server of servePage(), is for a story thumbnail. Nowhere without an address.
    Q_INVOKABLE void setThumbnailHost(const QString& address) {
        m_guard.answer = address.isEmpty() ? QList<QHostAddress>() : QList{QHostAddress(address)};
    }
    Q_INVOKABLE int thumbnailLookups() const { return m_guard.lookups; }
    Q_INVOKABLE void setFixtureFeedUrl(const QString& url) { m_fixtureFeed = url; }
    // Image requests still count, but the connection drops without an answer: no network.
    Q_INVOKABLE void setImagesOffline(bool offline) { m_imagesOffline = offline; }
    // A Read Later page saved now with `html` as its stored copy, as a successful save leaves it.
    Q_INVOKABLE qint64 savePage(const QString& url, const QString& html) {
        const auto account = m_store.accountByKind("readlater");
        const auto feeds = account ? m_store.feeds(account->id) : QList<rill::FeedRecord>();
        if (feeds.isEmpty()) return 0;
        const qint64 id = m_store.saveReadLater(feeds.first().id, url, QDateTime::currentSecsSinceEpoch());
        m_store.setReadLaterContent(id, QStringLiteral("Saved page"), {}, html);
        return id;
    }
    Q_INVOKABLE bool removeArticle(qint64 id) {
        QSqlQuery q(library());
        q.prepare("DELETE FROM articles WHERE id = ?");
        q.addBindValue(id);
        if (!q.exec()) return false;
        emit m_store.articlesChanged({});
        return true;
    }
    Q_INVOKABLE void cacheSavedPage(qint64 id) { m_controller->offlineImages()->cachePage(id); }
    Q_INVOKABLE int offlineDownloads() const { return m_controller->offlineImages()->pendingDownloads(); }
    Q_INVOKABLE int offlineServed() const { return m_controller->offlineImages()->servedCount(); }
    // The local address of the stored copy of `url` for the Read Later account, or "".
    Q_INVOKABLE QString offlineImageUrl(const QString& url) const {
        const auto account = m_store.accountByKind("readlater");
        return account ? m_controller->offlineImages()->localUrl(account->id, rill::normalizedImageUrl(QUrl(url))).toString() : QString();
    }
    // The User-Agent of every request the server has answered.
    Q_INVOKABLE QStringList userAgents() const { return m_agents; }
    // A loopback URL nothing listens on: loading it fails with "connection refused".
    Q_INVOKABLE QString closedUrl() {
        QTcpServer probe;
        probe.listen(QHostAddress::LocalHost, 0);
        const quint16 port = probe.serverPort();
        probe.close();
        return QStringLiteral("http://127.0.0.1:%1/").arg(port);
    }

public slots:
    void openUrl(const QUrl& url) { m_opened << url.toString(); }

private:
    // Tech with Alpha in it, then Beta, as seed() leaves them.
    bool seedSubscriptionsOnly() const {
        const auto folders = m_store.folders(m_accountId);
        const auto feeds = m_store.feeds(m_accountId);
        if (folders.size() != 1 || feeds.size() != 2) return false;
        const auto& tech = folders.first();
        const auto pristine = [&feeds](const QString& title, const QString& url, std::optional<qint64> folder) {
            return std::any_of(feeds.begin(), feeds.end(), [&](const rill::FeedRecord& feed) {
                return feed.title == title && feed.url == url && feed.folderId == folder && !feed.sortOrder
                    && feed.readingMode == rill::ReadingMode::Feed;
            });
        };
        return tech.title == "Tech" && !tech.parentId && !tech.sortOrder
            && pristine("Alpha", "https://alpha.example/feed", tech.id)
            && pristine("Beta", "https://beta.example/feed", std::nullopt);
    }
    // The store's own connection: another device's library may be open too.
    QSqlDatabase library() const {
        for (const auto& name : QSqlDatabase::connectionNames().filter("rill_"))
            if (auto db = QSqlDatabase::database(name, false); db.databaseName() == m_store.databasePath()) return db;
        qFatal("The library has no connection");
    }
    rill::Peer& other() {
        if (!m_other) {
            m_wall = QDateTime::currentMSecsSinceEpoch();
            m_other = std::make_unique<rill::Peer>(&m_wall);
            if (!m_other->open() || !m_other->store.enableReadLaterSync("otherdevice")) qFatal("The other device has no library");
        }
        return *m_other;
    }
    // What the other device did since the last time, as its files would bring it.
    bool deliver() {
        if (!m_store.readLaterSyncState() && !m_store.enableReadLaterSync("thisdevice")) return false;
        const auto segments = m_other->publish();
        return std::all_of(segments.begin(), segments.end(), [this](const QByteArray& segment) {
            return m_store.applyReadLaterSegment(QStringLiteral("otherdevice"), segment).ok;
        });
    }
    static void respondGif(QTcpSocket* s) {
        const auto gif = QByteArray::fromBase64("R0lGODlhAQABAIAAAAAAAP///ywAAAAAAQABAAACAUwAOw==");
        s->write("HTTP/1.1 200 OK\r\nContent-Type: image/gif\r\nCache-Control: no-store\r\nConnection: close\r\nContent-Length: "
                 + QByteArray::number(gif.size()) + "\r\n\r\n" + gif);
        s->disconnectFromHost();
    }
    void respond(QTcpSocket* s) {
        QByteArray& buf = m_requests[s];
        buf += s->readAll();
        if (!buf.contains("\r\n\r\n")) return;
        const QList<QByteArray> lines = buf.split('\n');
        const QByteArray path = lines.value(0).trimmed().split(' ').value(1);
        for (const QByteArray& line : lines)
            if (line.toLower().startsWith("user-agent:")) m_agents << QString::fromUtf8(line.mid(11).trimmed());
        m_requests.remove(s);
        if (path.startsWith("/hung/")) {
            if (path.mid(6).toInt() < m_hungReleased) respondGif(s); else m_hung.append(s);
            return;
        }
        if (path.startsWith("/images/")) {
            m_images << QString::fromUtf8(path);
            if (m_imagesOffline) { s->abort(); return; }
            if (path.endsWith("/thumbnail.png")) {
                QImage image(120, 80, QImage::Format_RGB32);
                image.fill(Qt::cyan);
                QBuffer png;
                png.open(QIODevice::WriteOnly);
                image.save(&png, "PNG");
                s->write("HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nConnection: close\r\nContent-Length: "
                         + QByteArray::number(png.size()) + "\r\n\r\n" + png.data());
            } else if (path.endsWith("/redirect")) {
                s->write("HTTP/1.1 302 Found\r\nLocation: " + path + "-target\r\nCache-Control: no-store\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
            } else {
                const auto gif = QByteArray::fromBase64("R0lGODlhAQABAIAAAAAAAP///ywAAAAAAQABAAACAUwAOw==");
                s->write("HTTP/1.1 200 OK\r\nContent-Type: image/gif\r\nCache-Control: no-store\r\nConnection: close\r\nContent-Length: "
                         + QByteArray::number(gif.size()) + "\r\n\r\n" + gif);
            }
            s->disconnectFromHost();
            return;
        }
        const auto page = m_pages.constFind(QString::fromUtf8(path));
        const bool found = page != m_pages.constEnd();
        const QByteArray body = found ? *page : QByteArray("not found");
        s->write(QByteArray(found ? "HTTP/1.1 200 OK\r\n" : "HTTP/1.1 404 Not Found\r\n")
                 + "Content-Type: text/html; charset=utf-8\r\nConnection: close\r\nContent-Length: "
                 + QByteArray::number(body.size()) + "\r\n\r\n" + body);
        s->disconnectFromHost();
    }

    std::unique_ptr<FakeHttpServer> m_login;
    std::unique_ptr<FakeWebDav> m_dav;
    qint64 m_wall = 0;
    std::unique_ptr<rill::Peer> m_other;
    QTcpServer m_server, m_hints, m_player;
    int m_playerRequests = 0;
    QHash<QString, QByteArray> m_pages;
    QHash<QTcpSocket*, QByteArray> m_requests;
    QStringList m_agents, m_images;
    FakeGuard m_guard;
    QString m_fixtureFeed = QStringLiteral("https://fixture.example/feed");
    bool m_imagesOffline = false;
    QList<QPointer<QTcpSocket>> m_hung;
    int m_hungCount = 0, m_hungReleased = 0;
    rill::Store& m_store;
    qint64 m_accountId;
    QList<qint64> m_seedIds;
    rill::ThemeProvider& m_theme;
    QString m_themeDir;
    LoopbackReader& m_reader;
    TestController* m_controller = nullptr;
    RecordingNotifier* m_notifier = nullptr;
    QStringList m_opened;
    QJsonArray m_captures;
};
}

int main(int argc, char** argv) {
    rill::OfflineImageCache::registerScheme();
    rill::startWebEngine();
    QGuiApplication app(argc, argv);
    QGuiApplication::setApplicationName("rill-qml-tests");

    QTemporaryDir tmp;
    if (!tmp.isValid() || !QDir(tmp.path()).mkdir("theme")) return 2;
    rill::Store store;
    if (!store.open(tmp.filePath("library.db"))) return 2;
    Settings settings(tmp.filePath("settings.ini"));
    settings.setViewMode(0);                        // All: the tests count the seed's 5 rows; mode tests set and restore it
    rill::ThemeProvider theme(tmp.path());
    // Screenshots use the desktop's actual font resolver. Keep other tests independent
    // of installed fonts and external fontconfig calls when switching themes.
    if (qEnvironmentVariableIsEmpty("RILL_CAPTURE_DIR"))
        theme.setFontResolver([](const QString& alias) { return alias; });
    QNetworkAccessManager nam;
    rill::SyncEngine engine(store);
    auto keys = std::make_shared<FakeKeyring>();
    auto providers = appProviders(store, nam, keys);
    providers.remove("local"); // Never fetch the fixture's local feeds.
    engine.setProviders(providers);
    LoopbackReader reader(&nam);
    FakeLookupImageCache offlineImages(store, &nam, tmp.filePath("offline-images"));
    TestController controller(store, engine, settings, theme, &reader);
    controller.setMinifluxKeyring(keys);
    controller.ensureDefaultAccounts();
    controller.setOfflineImages(&offlineImages);
    auto* desktop = new RecordingNotifier;
    controller.setNotifier(std::unique_ptr<Notifier>(desktop), [] { return true; });
    // Read Later sync with nothing to connect to. A test that connects syncs only when it says so.
    ReadLaterController::Options sync;
    sync.keys = keys;
    sync.notesFile = tmp.filePath("notes.json");
    constexpr int kHour = 60 * 60'000;
    sync.timing = {kHour, kHour, kHour, kHour, kHour, 0};
    controller.readLater()->start(sync);
    const QList<qint64> seedIds = seed(store);

    const qint64 localAccountId = store.accountByKind("local")->id;
    TestSeed testSeed(store, localAccountId, seedIds, theme, tmp.filePath("theme"), reader);
    testSeed.setNotifier(desktop);
    testSeed.setController(&controller);
    testSeed.catchPlayer();
    if (app.arguments().mid(1) == QStringList{"--serve-desktop-feed"}) {
        const auto feed = testSeed.desktopFeed().value("feed").toString();
        if (feed.isEmpty()) return 2;
        QTextStream(stdout) << feed << Qt::endl;
        return app.exec();
    }

    qmlRegisterSingletonInstance("Rill", 1, 0, "Theme", &theme);
    qmlRegisterSingletonInstance<AppController>("Rill", 1, 0, "App", &controller);
    qmlRegisterSingletonInstance("Rill", 1, 0, "TestSeed", &testSeed);
    for (const char* scheme : {"http", "https", "mailto"}) QDesktopServices::setUrlHandler(scheme, &testSeed, "openUrl");
    const int rc = quick_test_main(argc, argv, "rillqml", QUICK_TEST_SOURCE_DIR);
    for (const char* scheme : {"http", "https", "mailto"}) QDesktopServices::unsetUrlHandler(scheme);
    if (!rc && !testSeed.writeCaptureManifest()) {
        qWarning() << "Could not write desktop capture manifest";
        return 2;
    }
    return rc;
}
#include "main.moc"
