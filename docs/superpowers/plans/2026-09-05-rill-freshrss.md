# Rill FreshRSS and Packaging Implementation Plan (Plan 3 of 3)

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Sync with FreshRSS through its Google Reader compatible API (subscriptions, items, read/star state in both directions, mark-all-read), add account management to the app, give the Quick Test harness a real `App`, and package Rill for Omarchy (desktop entry, icons, AppStream metadata, PKGBUILD, check script).

**Architecture:** A `FreshRssClient` (QtNetwork, JSON) wraps the GReader endpoints; `FreshRssSource` implements the existing `Source` interface on top of it, so `SyncEngine` gains only state reconciliation and column-scoped account writes. Account setup and re-login live in `AppController` and a QML dialog plus a non-modal banner. Packaging is CMake install rules consumed by a PKGBUILD.

**Tech Stack:** C++20, Qt 6.11 (Core, Network, Sql, Gui, Quick, QuickTest, Test, WebEngineQuick), CMake/Ninja, makepkg, rsvg-convert, desktop-file-validate, appstreamcli.

**Spec:** `docs/superpowers/specs/2026-09-04-rill-design.md` — §7 (FreshRSS), §8 (queue drain), §17 (auth banner), §19 (packaging), plus the Plan 2 carry-overs in `docs/superpowers/plans/2026-09-05-rill-ui.md` ("Post-execution amendments").

## Global Constraints

- `rillcore` links only `Qt6::Core Qt6::Network Qt6::Sql`; `FreshRssClient` and `FreshRssSource` live in `rillcore` under `src/core/sources/`.
- GReader base is `<endpoint>/api/greader.php`; login `POST /accounts/ClientLogin` with `Email`/`Passwd` returns `Auth=<token>`; every call sends `Authorization: GoogleLogin auth=<token>`; edits need the write token from `GET /reader/api/0/token` sent as `T`; a 401 on an edit refreshes the write token once, a 401 on login-token calls surfaces the error `auth: <message>` (the prefix `auth:` is the contract the UI keys on). Passwords are never stored; the auth token is stored in `accounts.auth_token`.
- Item ids are stored in the long form `tag:google.com,2005:reader/item/<16 hex digits>`; short decimal ids from `stream/items/ids` are converted.
- First sync pulls subscriptions, unread ids, starred ids, and contents for unread ∪ starred ∪ last 30 days; incremental syncs use `stream/contents?ot=<last_sync_at − 300>` then reconcile flags from the id lists (server wins after the queue drained).
- Queue drain: actions with 10 or more failed attempts are dropped with a warning; a drain stops at the first `auth:` failure.
- Account writes from the engine use column-scoped setters, never whole-record `updateAccount`.
- Packaging: install prefix `/usr`, binary `/usr/bin/rill`, desktop file `rill.desktop` (`Exec=rill %u`, `Categories=Network;Feed;`, `MimeType=text/x-opml+xml;`, `StartupNotify=true`), hicolor icons 16/32/48/64/128/256/512 from one SVG, AppStream `org.rill.Rill.metainfo.xml`, `PKGBUILD` depending on `qt6-base qt6-declarative qt6-webengine qt6-svg` with `cmake ninja` makedepends. `desktop-file-validate` and `appstreamcli validate` must pass.
- Never launch the GUI on the live desktop; offscreen runs need `QT_FORCE_STDERR_LOGGING=1 QT_QPA_PLATFORM=offscreen QTWEBENGINE_CHROMIUM_FLAGS="--no-sandbox --disable-gpu"`.
- Conventional commits ending with the Co-Authored-By and Claude-Session trailers used in this repository.
- Build: `cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug` (re-run after CMake edits), `cmake --build build`, `QT_FORCE_STDERR_LOGGING=1 ctest --test-dir build --output-on-failure`.

---

## File structure (this plan)

| Path | Responsibility |
|---|---|
| `src/core/store/Store.h/.cpp` | Modify: `setAccountSyncResult`, `setAccountAuthToken`, `setAccountMarkReadOnScroll`, `applyRemoteState`, `remoteIdsForAccount` |
| `src/core/sync/ActionQueue.cpp` | Modify: poison cap, stop on `auth:` |
| `src/core/sync/SyncEngine.h/.cpp` | Modify: state reconciliation after items, column-scoped finish |
| `src/core/sources/FreshRssClient.h/.cpp` | New: GReader HTTP client and JSON parsing |
| `src/core/sources/FreshRssSource.h/.cpp` | New: `Source` implementation |
| `src/app/AppController.h/.cpp` | Modify: add/remove/re-login FreshRSS accounts, `authRequired` signal |
| `src/app/main.cpp` | Modify: factory creates `FreshRssSource` |
| `src/app/qml/Banner.qml`, `FreshRssDialog.qml`, `SettingsPage.qml`, `Main.qml` | Account UI |
| `tests/core/FakeGReaderServer.h/.cpp`, `tests/core/tst_freshrssclient.cpp`, `tst_freshrsssource.cpp`, `tst_store.cpp`, `tst_actionqueue.cpp`, `tst_syncengine.cpp` | Core tests |
| `tests/app/tst_appcontroller.cpp` | Account management tests |
| `tests/qml/main.cpp`, `tests/qml/tst_main.qml`, `tests/qml/tst_articlelist.qml` | Harness with a real `App` and layout/list tests |
| `data/rill.desktop`, `data/rill.svg`, `data/org.rill.Rill.metainfo.xml`, `CMakeLists.txt`, `src/app/CMakeLists.txt`, `PKGBUILD`, `scripts/check.sh`, `README.md`, `docs/MOTION-CHECKLIST.md` | Packaging and docs |

---

### Task 1: Store account setters, remote state application, queue hardening, engine reconciliation

**Files:**
- Modify: `src/core/store/Store.h`, `src/core/store/Store.cpp`, `src/core/sync/ActionQueue.cpp`, `src/core/sync/SyncEngine.h`, `src/core/sync/SyncEngine.cpp`, `src/app/AppController.cpp`, `tests/core/tst_store.cpp`, `tests/core/tst_actionqueue.cpp`, `tests/core/tst_syncengine.cpp`, `tests/core/FakeSource.h`

**Interfaces:**
- Produces:
  ```cpp
  void Store::setAccountSyncResult(qint64 id, qint64 lastSyncAt, const QString& error);   // emits accountsChanged
  void Store::setAccountAuthToken(qint64 id, const QString& token);                        // emits accountsChanged
  void Store::setAccountMarkReadOnScroll(qint64 id, bool on);                              // emits accountsChanged
  struct RemoteStateResult { int readChanged = 0; int starChanged = 0; };
  RemoteStateResult Store::applyRemoteState(qint64 accountId, const QSet<QString>& unreadRemoteIds, const QSet<QString>& starredRemoteIds);
      // for every article of the account that has a remote_id: is_read = !unread.contains, is_starred = starred.contains; one bulk; emits articlesChanged once when anything changed
  QSet<QString> Store::remoteIdsForAccount(qint64 accountId) const;
  ```
  `ActionQueue::drainNext` drops actions with `attempts >= 10` (removing them, logging) and stops the drain when a push fails with an error starting with `auth:` (remaining actions stay queued). `SyncEngine` calls `fetchStateIds` after `applyBatch` and applies the snapshot when `available`; `finishAccount` uses `setAccountSyncResult`. `AppController::setMarkReadOnScroll` uses the column setter.

- [ ] **Step 1: Write the failing tests**

Add to `tests/core/tst_store.cpp`:
```cpp
    void accountColumnSetters() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; a.username = "me"; const qint64 id = s.addAccount(a);
        QSignalSpy spy(&s, &Store::accountsChanged);
        s.setAccountSyncResult(id, 1234, "oops");
        s.setAccountAuthToken(id, "tok");
        s.setAccountMarkReadOnScroll(id, true);
        const auto got = *s.account(id);
        QCOMPARE(got.lastSyncAt, 1234); QCOMPARE(got.lastError, "oops"); QCOMPARE(got.authToken, "tok");
        QVERIFY(got.markReadOnScroll); QCOMPARE(got.username, "me");     // untouched columns survive
        QCOMPARE(spy.count(), 3);
    }
    void applyRemoteStateFlipsFlags() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = s.addAccount(a);
        FeedRecord f; f.accountId = acc; f.url = "https://fr/feed"; f.title = "FR"; f.remoteId = "feed/https://fr/feed"; const qint64 feed = s.upsertFeed(f);
        auto remote = [&](const QString& rid, bool read, bool star) {
            ArticleRecord r; r.feedId = feed; r.remoteId = rid; r.guid = rid; r.title = rid; r.publishedAt = 1; r.fetchedAt = 1; r.isRead = read; r.isStarred = star;
            return s.insertRemoteArticle(r);
        };
        const qint64 a1 = remote("tag:1", false, false), a2 = remote("tag:2", true, true), a3 = remote("tag:3", false, false);
        QCOMPARE(s.remoteIdsForAccount(acc), (QSet<QString>{"tag:1", "tag:2", "tag:3"}));
        QSignalSpy spy(&s, &Store::articlesChanged);
        const auto r = s.applyRemoteState(acc, {"tag:2"}, {"tag:1", "tag:3"});
        QCOMPARE(r.readChanged, 3);                                       // a1 → read, a2 → unread, a3 → read
        QCOMPARE(r.starChanged, 3);
        QCOMPARE(spy.count(), 1);
        QVERIFY(s.article(a1)->isRead); QVERIFY(s.article(a1)->isStarred);
        QVERIFY(!s.article(a2)->isRead); QVERIFY(!s.article(a2)->isStarred);
        QVERIFY(s.article(a3)->isRead); QVERIFY(s.article(a3)->isStarred);
        const auto again = s.applyRemoteState(acc, {"tag:2"}, {"tag:1", "tag:3"});
        QCOMPARE(again.readChanged + again.starChanged, 0);
        QCOMPARE(spy.count(), 1);                                         // nothing changed → no signal
    }
```

Add to `tests/core/tst_actionqueue.cpp`:
```cpp
    void dropsPoisonedActions() {
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        ActionQueue q(s);
        q.record(acc, art1, "read", 1);
        const qint64 id = s.pendingActions(acc)[0].id;
        for (int i = 0; i < 10; ++i) s.bumpActionAttempts(id);
        FakeSource src;
        std::optional<ActionQueue::DrainResult> result;
        q.drain(src, acc, [&](ActionQueue::DrainResult r) { result = r; });
        QTRY_VERIFY(result.has_value());
        QCOMPARE(src.pushed.size(), 0);
        QCOMPARE(s.pendingActionCount(), 0);                              // dropped, not retried
    }
    void stopsAtAuthFailure() {
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        ActionQueue q(s);
        q.record(acc, art1, "read", 1);
        q.record(acc, art2, "star", 2);
        FakeSource src;
        src.failActions.insert("read");
        src.failureMessage = "auth: token expired";
        std::optional<ActionQueue::DrainResult> result;
        q.drain(src, acc, [&](ActionQueue::DrainResult r) { result = r; });
        QTRY_VERIFY(result.has_value());
        QCOMPARE(result->failed, 1);
        QCOMPARE(result->pushed, 0);                                      // star never attempted
        QCOMPARE(s.pendingActionCount(), 2);
        QCOMPARE(s.pendingActions(acc)[0].attempts, 1);
    }
```
and give `FakeSource` (`tests/core/FakeSource.h`) a `QString failureMessage = "push failed";` used in place of the literal in `pushAction`.

Add to `tests/core/tst_syncengine.cpp`:
```cpp
    void appliesRemoteStateAfterItems() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 acc = s.addAccount(a);
        FeedRecord f; f.accountId = acc; f.url = "https://x/feed"; f.title = "X"; f.remoteId = "feed/https://x/feed"; const qint64 feed = s.upsertFeed(f);
        ArticleRecord old; old.feedId = feed; old.remoteId = "tag:old"; old.guid = "tag:old"; old.title = "old"; old.publishedAt = 1; old.fetchedAt = 1;
        const qint64 oldId = s.insertRemoteArticle(old);
        SyncEngine e(s); e.setClock([] { return kNow; });
        e.setSourceFactory([&](const AccountRecord&, QObject* parent) -> Source* {
            auto* src = new FakeSource(parent);
            ArticleRecord fresh; fresh.remoteId = "tag:new"; fresh.guid = "tag:new"; fresh.title = "new"; fresh.publishedAt = 2; fresh.fetchedAt = 2; fresh.feedRemoteId = "feed/https://x/feed";
            src->batch.remoteArticles << fresh;
            src->state.available = true;
            src->state.unreadRemoteIds = {"tag:new"};                    // server says old is read, new unread
            src->state.starredRemoteIds = {"tag:old"};
            return src;
        });
        RUN_AND_WAIT(e, e.refreshAll(true));
        QVERIFY(s.article(oldId)->isRead);
        QVERIFY(s.article(oldId)->isStarred);
        const auto arts = s.articles({ViewKind::Unread});
        QCOMPARE(arts.size(), 1);
        QCOMPARE(arts[0].title, "new");
        QCOMPARE(s.account(acc)->lastSyncAt, kNow);
    }
    void finishAccountDoesNotClobberConcurrentWrites() {
        Store s; QVERIFY(s.open(":memory:"));
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; a.authToken = "old"; const qint64 acc = s.addAccount(a);
        SyncEngine e(s); e.setClock([] { return kNow; });
        e.setSourceFactory([&](const AccountRecord&, QObject* parent) -> Source* {
            auto* src = new FakeSource(parent);
            src->onFetchItems = [&] { s.setAccountAuthToken(acc, "refreshed"); };   // token refreshed mid-sync
            return src;
        });
        RUN_AND_WAIT(e, e.refreshAll(true));
        QCOMPARE(s.account(acc)->authToken, "refreshed");
        QCOMPARE(s.account(acc)->lastSyncAt, kNow);
    }
```
and extend `FakeSource` with `rill::StateSnapshot state;` returned by `fetchStateIds`, and `std::function<void()> onFetchItems;` invoked at the start of `fetchItems` when set.

- [ ] **Step 2: Build and confirm failure**

`cmake --build build`. Expected: compile errors for the new Store methods and FakeSource members.

- [ ] **Step 3: Implement**

`Store.h`: add the declarations from the interface block (`RemoteStateResult` struct before the class).

`Store.cpp`:
```cpp
void Store::setAccountSyncResult(qint64 id, qint64 lastSyncAt, const QString& error) {
    QSqlQuery q(m_db);
    q.prepare("UPDATE accounts SET last_sync_at = ?, last_error = ? WHERE id = ?");
    q.addBindValue(lastSyncAt); q.addBindValue(nullIfEmpty(error)); q.addBindValue(id);
    if (exec(q, "setAccountSyncResult")) emit accountsChanged();
}

void Store::setAccountAuthToken(qint64 id, const QString& token) {
    QSqlQuery q(m_db);
    q.prepare("UPDATE accounts SET auth_token = ? WHERE id = ?");
    q.addBindValue(nullIfEmpty(token)); q.addBindValue(id);
    if (exec(q, "setAccountAuthToken")) emit accountsChanged();
}

void Store::setAccountMarkReadOnScroll(qint64 id, bool on) {
    QSqlQuery q(m_db);
    q.prepare("UPDATE accounts SET mark_read_on_scroll = ? WHERE id = ?");
    q.addBindValue(on ? 1 : 0); q.addBindValue(id);
    if (exec(q, "setAccountMarkReadOnScroll")) emit accountsChanged();
}

QSet<QString> Store::remoteIdsForAccount(qint64 accountId) const {
    QSet<QString> out;
    QSqlQuery q(m_db);
    q.prepare("SELECT a.remote_id FROM articles a JOIN feeds f ON f.id = a.feed_id WHERE f.account_id = ? AND a.remote_id IS NOT NULL");
    q.addBindValue(accountId);
    if (!exec(q, "remoteIdsForAccount")) return out;
    while (q.next()) out.insert(q.value(0).toString());
    return out;
}

RemoteStateResult Store::applyRemoteState(qint64 accountId, const QSet<QString>& unread, const QSet<QString>& starred) {
    RemoteStateResult result;
    beginBulk();
    QSqlQuery q(m_db);
    q.prepare("SELECT a.id, a.remote_id, a.is_read, a.is_starred FROM articles a JOIN feeds f ON f.id = a.feed_id "
              "WHERE f.account_id = ? AND a.remote_id IS NOT NULL");
    q.addBindValue(accountId);
    if (exec(q, "applyRemoteState/select")) {
        while (q.next()) {
            const qint64 id = q.value(0).toLongLong();
            const QString rid = q.value(1).toString();
            const bool wantRead = !unread.contains(rid), wantStar = starred.contains(rid);
            if (q.value(2).toBool() != wantRead) { setRead(id, wantRead); ++result.readChanged; }
            if (q.value(3).toBool() != wantStar) { setStarred(id, wantStar); ++result.starChanged; }
        }
    }
    endBulk();
    return result;
}
```
(`setRead`/`setStarred` already route their signal through the bulk coalescing, so `articlesChanged` fires once at `endBulk`, and not at all when nothing changed — verify `signalArticlesChanged` only marks pending when called.)

`ActionQueue.cpp` `drainNext`:
```cpp
    if (remaining.isEmpty()) { done(acc); return; }
    const PendingAction next = remaining.takeFirst();
    if (next.attempts >= kMaxAttempts) {
        qCWarning(rillSync) << "dropping action after" << next.attempts << "attempts:" << next.action << next.scope;
        m_store.removeAction(next.id);
        drainNext(source, std::move(remaining), acc, std::move(done));
        return;
    }
    ...
    src->pushAction(next, article, [...](Result<Unit> r) mutable {
        if (r.ok) { m_store.removeAction(next.id); ++acc.pushed; }
        else {
            m_store.bumpActionAttempts(next.id); ++acc.failed;
            qCWarning(rillSync) << "push failed" << next.action << r.error;
            if (r.error.startsWith("auth:")) { done(acc); return; }        // stop; nothing else can succeed now
        }
        drainNext(*src, std::move(remaining), acc, std::move(done));
    });
```
with `static constexpr int kMaxAttempts = 10;` in the anonymous namespace.

`SyncEngine.cpp`: in `runAccount`'s `fetchItems` callback, after `applyBatch`, call
```cpp
                source->fetchStateIds([this, source, account](Result<StateSnapshot> state) {
                    if (state.ok && state.value.available) {
                        const auto r = m_store.applyRemoteState(account.id, state.value.unreadRemoteIds, state.value.starredRemoteIds);
                        qCInfo(rillSync) << "reconciled" << account.name << "read" << r.readChanged << "star" << r.starChanged;
                    }
                    finishAccount(source, account, QString());
                });
```
and change `finishAccount` to:
```cpp
void SyncEngine::finishAccount(Source* source, AccountRecord account, const QString& error) {
    if (!error.isEmpty()) qCWarning(rillSync) << "account" << account.name << "failed:" << error;
    m_store.setAccountSyncResult(account.id, error.isEmpty() ? m_now() : account.lastSyncAt, error);
    emit accountFinished(account.id, error);
    source->deleteLater();
    runNext();
}
```
`AppController::setMarkReadOnScroll`: replace the read-modify-write with `m_store.setAccountMarkReadOnScroll(accountId, on)` after the existing early return.

`FakeSource.h`: add the three members and use them (`fetchStateIds` returns `state`; `fetchItems` invokes `onFetchItems` first; `pushAction` fails with `failureMessage`).

- [ ] **Step 4: Build and run**

`cmake --build build && QT_FORCE_STDERR_LOGGING=1 ctest --test-dir build --output-on-failure`. Expected: all suites pass including the six new slots.

- [ ] **Step 5: Commit**

`git add -A && git commit -m "feat(sync): remote state reconciliation, column-scoped account writes, queue poison cap and auth stop"`

---

### Task 2: FreshRssClient — GReader HTTP client and a fake GReader server

**Files:**
- Create: `src/core/sources/FreshRssClient.h`, `src/core/sources/FreshRssClient.cpp`, `tests/core/FakeGReaderServer.h`, `tests/core/FakeGReaderServer.cpp`, `tests/core/tst_freshrssclient.cpp`
- Modify: `src/core/CMakeLists.txt`, `tests/core/CMakeLists.txt`

**Interfaces:**
- Produces (namespace `rill`):
  ```cpp
  struct GReaderSubscription { QString id, title, url, htmlUrl; QList<QPair<QString, QString>> categories; };   // (id, label)
  struct GReaderItem { QString id, title, url, author, contentHtml, feedStreamId; qint64 published = 0; QStringList categories; };
  struct GReaderContents { QList<GReaderItem> items; QString continuation; };
  class FreshRssClient : public QObject {
    FreshRssClient(QNetworkAccessManager* nam, QObject* parent = nullptr);
    void setEndpoint(const QString& endpoint);        // e.g. https://rss.example.com (no trailing path)
    void setAuthToken(const QString& token);
    QString authToken() const;
    static QString longItemId(const QString& shortOrLong);   // "12345" -> "tag:google.com,2005:reader/item/0000000000003039"; long ids pass through
    static QString shortItemId(const QString& longId);       // hex -> decimal string
    void login(const QString& email, const QString& password, Callback<QString> done);            // resolves the Auth token; error "auth: ..." on 401/403
    void subscriptionList(Callback<QList<GReaderSubscription>> done);
    void streamItemIds(const QString& stream, const QString& excludeTag, int n, Callback<QStringList> done);   // long ids
    void streamContents(const QString& stream, qint64 olderThan, int n, const QString& continuation, Callback<GReaderContents> done);
    void itemContents(const QStringList& longIds, Callback<QList<GReaderItem>> done);              // batches of 100 internally
    void editTag(const QStringList& longIds, const QString& addTag, const QString& removeTag, Callback<Unit> done);
    void markAllAsRead(const QString& stream, qint64 cutoffSecs, Callback<Unit> done);
  };
  ```
  Every request sets the Rill user agent, a 20 s timeout, and `Authorization: GoogleLogin auth=<token>` when a token is set. Edits fetch `/reader/api/0/token` lazily and retry once with a fresh write token on 401. HTTP errors resolve `failure("http <code>: <reason>")`, 401/403 on non-login calls resolve `failure("auth: <reason>")`. Stream names: `user/-/state/com.google/reading-list`, `.../read`, `.../starred`, `feed/<url>`, `user/-/label/<name>`.
- `FakeGReaderServer` (tests): a `FakeHttpServer` subclass-like helper exposing `baseUrl()`, a configurable `validToken` and `writeToken`, in-memory subscriptions/items, and records of edit calls; it implements the endpoint set above with the JSON shapes FreshRSS produces.

- [ ] **Step 1: Write the fake server and failing tests**

`tests/core/FakeGReaderServer.h`:
```cpp
#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include "FakeHttpServer.h"

// Minimal FreshRSS "Google Reader API" emulation for tests.
class FakeGReaderServer : public QObject {
    Q_OBJECT
public:
    struct Item { QString longId, title, url, author, content, feedStreamId; qint64 published = 0; bool read = false; bool starred = false; QStringList labels; };
    struct Subscription { QString id, title, url, htmlUrl; QList<QPair<QString, QString>> categories; };

    explicit FakeGReaderServer(QObject* parent = nullptr);
    QString baseUrl() const { return m_http.baseUrl(); }   // pass this as the account endpoint

    QString email = "me@example.com", password = "secret", validToken = "AUTHTOKEN", writeToken = "WRITETOKEN";
    bool rejectWriteTokenOnce = false;                       // first edit with the current write token → 401, forcing a refresh
    QList<Subscription> subscriptions;
    QList<Item> items;
    QList<QString> editCalls;                                // "add:<tag>|<ids>" / "remove:<tag>|<ids>"
    QList<QString> markAllCalls;                             // "<stream>|<ts>"
    int loginCalls = 0, tokenCalls = 0;
    QList<FakeHttpServer::Request>& requests() { return m_http.requests; }

private:
    FakeHttpServer::Response handle(const FakeHttpServer::Request& req);
    bool authorized(const FakeHttpServer::Request& req) const;
    FakeHttpServer m_http;
};
```

`tests/core/FakeGReaderServer.cpp`:
```cpp
#include "FakeGReaderServer.h"
#include <QJsonDocument>
#include <QUrlQuery>

static QHash<QString, QStringList> formValues(const QString& body) {
    QHash<QString, QStringList> out;
    for (const auto& pair : QUrlQuery(body).queryItems(QUrl::FullyDecoded)) out[pair.first] << pair.second;
    return out;
}

FakeGReaderServer::FakeGReaderServer(QObject* parent) : QObject(parent) {
    const auto h = [this](const FakeHttpServer::Request& r) { return handle(r); };
    for (const char* path : {"/api/greader.php/accounts/ClientLogin", "/api/greader.php/reader/api/0/token",
                             "/api/greader.php/reader/api/0/subscription/list", "/api/greader.php/reader/api/0/stream/items/ids",
                             "/api/greader.php/reader/api/0/stream/items/contents", "/api/greader.php/reader/api/0/edit-tag",
                             "/api/greader.php/reader/api/0/mark-all-as-read",
                             "/api/greader.php/reader/api/0/stream/contents/user/-/state/com.google/reading-list"})
        m_http.route(QString::fromLatin1(path), h);
}

bool FakeGReaderServer::authorized(const FakeHttpServer::Request& req) const {
    return req.headers.value("authorization") == "GoogleLogin auth=" + validToken;
}

static QJsonObject itemJson(const FakeGReaderServer::Item& it) {
    QJsonArray cats;
    if (it.read) cats << "user/-/state/com.google/read";
    if (it.starred) cats << "user/-/state/com.google/starred";
    for (const auto& l : it.labels) cats << ("user/-/label/" + l);
    return {{"id", it.longId}, {"title", it.title}, {"published", it.published}, {"author", it.author},
            {"canonical", QJsonArray{QJsonObject{{"href", it.url}}}}, {"alternate", QJsonArray{QJsonObject{{"href", it.url}}}},
            {"summary", QJsonObject{{"content", it.content}}}, {"origin", QJsonObject{{"streamId", it.feedStreamId}}}, {"categories", cats}};
}

FakeHttpServer::Response FakeGReaderServer::handle(const FakeHttpServer::Request& req) {
    FakeHttpServer::Response res;
    const QString path = req.path.mid(QString("/api/greader.php").size());
    const auto query = QUrlQuery(req.query);
    const auto form = formValues(QString::fromUtf8(req.body));
    auto json = [&](const QJsonObject& o) { res.body = QJsonDocument(o).toJson(QJsonDocument::Compact); res.headers["Content-Type"] = "application/json"; return res; };

    if (path == "/accounts/ClientLogin") {
        ++loginCalls;
        if (form.value("Email").value(0) == email && form.value("Passwd").value(0) == password) { res.body = "SID=x\nLSID=y\nAuth=" + validToken.toUtf8() + "\n"; return res; }
        res.status = 401; res.body = "Error=BadAuthentication"; return res;
    }
    if (!authorized(req)) { res.status = 401; res.body = "Unauthorized"; return res; }
    if (path == "/reader/api/0/token") { ++tokenCalls; res.body = writeToken.toUtf8(); return res; }
    if (path == "/reader/api/0/subscription/list") {
        QJsonArray subs;
        for (const auto& s : subscriptions) {
            QJsonArray cats; for (const auto& c : s.categories) cats << QJsonObject{{"id", c.first}, {"label", c.second}};
            subs << QJsonObject{{"id", s.id}, {"title", s.title}, {"url", s.url}, {"htmlUrl", s.htmlUrl}, {"categories", cats}};
        }
        return json({{"subscriptions", subs}});
    }
    if (path == "/reader/api/0/stream/items/ids") {
        const QString s = query.queryItemValue("s"), xt = query.queryItemValue("xt");
        QJsonArray refs;
        for (const auto& it : items) {
            const bool inStream = s.endsWith("reading-list") || (s.endsWith("starred") && it.starred);
            const bool excluded = xt.endsWith("/read") && it.read;
            if (inStream && !excluded) refs << QJsonObject{{"id", QString::number(it.longId.right(16).toULongLong(nullptr, 16))}};
        }
        return json({{"itemRefs", refs}});
    }
    if (path == "/reader/api/0/stream/items/contents") {
        QJsonArray out;
        for (const auto& id : form.value("i")) for (const auto& it : items) if (it.longId == id) out << itemJson(it);
        return json({{"items", out}});
    }
    if (path.startsWith("/reader/api/0/stream/contents/")) {
        const qint64 ot = query.queryItemValue("ot").toLongLong();
        QJsonArray out;
        for (const auto& it : items) if (it.published >= ot) out << itemJson(it);
        return json({{"items", out}, {"continuation", ""}});
    }
    if (path == "/reader/api/0/edit-tag" || path == "/reader/api/0/mark-all-as-read") {
        if (form.value("T").value(0) != writeToken || rejectWriteTokenOnce) { rejectWriteTokenOnce = false; res.status = 401; res.body = "Unauthorized"; return res; }
        if (path == "/reader/api/0/edit-tag") {
            const QStringList ids = form.value("i");
            for (const auto& tag : form.value("a")) { editCalls << "add:" + tag + "|" + ids.join(","); for (auto& it : items) if (ids.contains(it.longId)) { if (tag.endsWith("/read")) it.read = true; if (tag.endsWith("/starred")) it.starred = true; } }
            for (const auto& tag : form.value("r")) { editCalls << "remove:" + tag + "|" + ids.join(","); for (auto& it : items) if (ids.contains(it.longId)) { if (tag.endsWith("/read")) it.read = false; if (tag.endsWith("/starred")) it.starred = false; } }
        } else {
            markAllCalls << form.value("s").value(0) + "|" + form.value("ts").value(0);
        }
        res.body = "OK"; return res;
    }
    res.status = 404; return res;
}
```

`tests/core/tst_freshrssclient.cpp`:
```cpp
#include <QtTest>
#include <QNetworkAccessManager>
#include "sources/FreshRssClient.h"
#include "FakeGReaderServer.h"

using namespace rill;

template <class T> static std::optional<Result<T>> wait(std::function<void(Callback<T>)> start) {
    std::optional<Result<T>> out;
    start([&](Result<T> r) { out = r; });
    QTRY_VERIFY_WITH_TIMEOUT(out.has_value(), 5000);
    return out;
}

class tst_freshrssclient : public QObject {
    Q_OBJECT
    QNetworkAccessManager nam;
    static FakeGReaderServer::Item item(const QString& hex, const QString& title, qint64 published, bool read = false, bool star = false) {
        FakeGReaderServer::Item it; it.longId = "tag:google.com,2005:reader/item/" + hex; it.title = title; it.url = "https://site/" + title;
        it.author = "A"; it.content = "<p>" + title + "</p>"; it.feedStreamId = "feed/https://site/feed"; it.published = published; it.read = read; it.starred = star; return it;
    }
private slots:
    void idConversion() {
        QCOMPARE(FreshRssClient::longItemId("12345"), "tag:google.com,2005:reader/item/0000000000003039");
        QCOMPARE(FreshRssClient::longItemId("tag:google.com,2005:reader/item/0000000000003039"), "tag:google.com,2005:reader/item/0000000000003039");
        QCOMPARE(FreshRssClient::shortItemId("tag:google.com,2005:reader/item/0000000000003039"), "12345");
    }
    void loginStoresTokenAndRejectsBadPassword() {
        FakeGReaderServer srv;
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl());
        std::optional<Result<QString>> r;
        c.login("me@example.com", "secret", [&](Result<QString> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        QVERIFY2(r->ok, qPrintable(r->error));
        QCOMPARE(r->value, "AUTHTOKEN");
        QCOMPARE(c.authToken(), "AUTHTOKEN");
        std::optional<Result<QString>> bad;
        c.login("me@example.com", "wrong", [&](Result<QString> x) { bad = x; });
        QTRY_VERIFY(bad.has_value());
        QVERIFY(!bad->ok);
        QVERIFY(bad->error.startsWith("auth:"));
    }
    void subscriptionsParse() {
        FakeGReaderServer srv;
        srv.subscriptions << FakeGReaderServer::Subscription{"feed/https://site/feed", "Site", "https://site/feed", "https://site/", {{"user/-/label/News", "News"}}};
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        std::optional<Result<QList<GReaderSubscription>>> r;
        c.subscriptionList([&](Result<QList<GReaderSubscription>> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        QVERIFY(r->ok);
        QCOMPARE(r->value.size(), 1);
        QCOMPARE(r->value[0].id, "feed/https://site/feed");
        QCOMPARE(r->value[0].categories[0].second, "News");
        QCOMPARE(srv.requests()[0].headers.value("authorization"), "GoogleLogin auth=AUTHTOKEN");
    }
    void unauthorizedIsAuthError() {
        FakeGReaderServer srv;
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("STALE");
        std::optional<Result<QList<GReaderSubscription>>> r;
        c.subscriptionList([&](Result<QList<GReaderSubscription>> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        QVERIFY(!r->ok);
        QVERIFY(r->error.startsWith("auth:"));
    }
    void idsAndContents() {
        FakeGReaderServer srv;
        srv.items << item("0000000000000001", "one", 100) << item("0000000000000002", "two", 200, true, true) << item("0000000000000003", "three", 300);
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        std::optional<Result<QStringList>> unread;
        c.streamItemIds("user/-/state/com.google/reading-list", "user/-/state/com.google/read", 10000, [&](Result<QStringList> x) { unread = x; });
        QTRY_VERIFY(unread.has_value());
        QCOMPARE(unread->value, (QStringList{"tag:google.com,2005:reader/item/0000000000000001", "tag:google.com,2005:reader/item/0000000000000003"}));
        std::optional<Result<QStringList>> starred;
        c.streamItemIds("user/-/state/com.google/starred", QString(), 10000, [&](Result<QStringList> x) { starred = x; });
        QTRY_VERIFY(starred.has_value());
        QCOMPARE(starred->value, (QStringList{"tag:google.com,2005:reader/item/0000000000000002"}));
        std::optional<Result<QList<GReaderItem>>> contents;
        c.itemContents(unread->value + starred->value, [&](Result<QList<GReaderItem>> x) { contents = x; });
        QTRY_VERIFY(contents.has_value());
        QCOMPARE(contents->value.size(), 3);
        const auto& two = contents->value[2];
        QCOMPARE(two.title, "two"); QCOMPARE(two.url, "https://site/two"); QCOMPARE(two.feedStreamId, "feed/https://site/feed");
        QVERIFY(two.categories.contains("user/-/state/com.google/read")); QVERIFY(two.categories.contains("user/-/state/com.google/starred"));
        QCOMPARE(two.published, 200);
    }
    void streamContentsSinceAndBatches() {
        FakeGReaderServer srv;
        for (int i = 1; i <= 250; ++i) srv.items << item(QString("%1").arg(i, 16, 16, QChar('0')), QString("n%1").arg(i), i);
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        std::optional<Result<GReaderContents>> r;
        c.streamContents("user/-/state/com.google/reading-list", 200, 500, QString(), [&](Result<GReaderContents> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        QCOMPARE(r->value.items.size(), 51);
        QStringList ids; for (int i = 1; i <= 250; ++i) ids << ("tag:google.com,2005:reader/item/" + QString("%1").arg(i, 16, 16, QChar('0')));
        std::optional<Result<QList<GReaderItem>>> all;
        const int before = srv.requests().size();
        c.itemContents(ids, [&](Result<QList<GReaderItem>> x) { all = x; });
        QTRY_VERIFY_WITH_TIMEOUT(all.has_value(), 10000);
        QCOMPARE(all->value.size(), 250);
        QCOMPARE(srv.requests().size() - before, 3);                     // 100 + 100 + 50
    }
    void editTagRefreshesWriteTokenOnce() {
        FakeGReaderServer srv;
        srv.items << item("0000000000000001", "one", 100);
        srv.rejectWriteTokenOnce = true;
        FreshRssClient c(&nam); c.setEndpoint(srv.baseUrl()); c.setAuthToken("AUTHTOKEN");
        std::optional<Result<Unit>> r;
        c.editTag({"tag:google.com,2005:reader/item/0000000000000001"}, "user/-/state/com.google/read", QString(), [&](Result<Unit> x) { r = x; });
        QTRY_VERIFY(r.has_value());
        QVERIFY2(r->ok, qPrintable(r->error));
        QCOMPARE(srv.tokenCalls, 2);
        QCOMPARE(srv.editCalls.size(), 1);
        QVERIFY(srv.items[0].read);
        std::optional<Result<Unit>> m;
        c.markAllAsRead("feed/https://site/feed", 1700000000, [&](Result<Unit> x) { m = x; });
        QTRY_VERIFY(m.has_value());
        QVERIFY(m->ok);
        QCOMPARE(srv.markAllCalls, (QList<QString>{"feed/https://site/feed|1700000000000000"}));
        QCOMPARE(srv.tokenCalls, 2);                                      // cached write token reused
    }
};
QTEST_GUILESS_MAIN(tst_freshrssclient)
#include "tst_freshrssclient.moc"
```
Register: `rill_add_test(tst_freshrssclient FakeHttpServer.h FakeHttpServer.cpp FakeGReaderServer.h FakeGReaderServer.cpp)`.

- [ ] **Step 2: Build and confirm failure**

Expected: `sources/FreshRssClient.h: No such file`.

- [ ] **Step 3: Implement**

`src/core/sources/FreshRssClient.h`:
```cpp
#pragma once
#include <QNetworkAccessManager>
#include <QObject>
#include <QStringList>
#include "Source.h"

namespace rill {

struct GReaderSubscription { QString id, title, url, htmlUrl; QList<QPair<QString, QString>> categories; };
struct GReaderItem { QString id, title, url, author, contentHtml, feedStreamId; qint64 published = 0; QStringList categories; };
struct GReaderContents { QList<GReaderItem> items; QString continuation; };

class FreshRssClient : public QObject {
    Q_OBJECT
public:
    explicit FreshRssClient(QNetworkAccessManager* nam, QObject* parent = nullptr);
    void setEndpoint(const QString& endpoint) { m_endpoint = endpoint; while (m_endpoint.endsWith('/')) m_endpoint.chop(1); }
    void setAuthToken(const QString& token) { m_token = token; }
    QString authToken() const { return m_token; }

    static QString longItemId(const QString& shortOrLong);
    static QString shortItemId(const QString& longId);

    void login(const QString& email, const QString& password, Callback<QString> done);
    void subscriptionList(Callback<QList<GReaderSubscription>> done);
    void streamItemIds(const QString& stream, const QString& excludeTag, int n, Callback<QStringList> done);
    void streamContents(const QString& stream, qint64 olderThan, int n, const QString& continuation, Callback<GReaderContents> done);
    void itemContents(const QStringList& longIds, Callback<QList<GReaderItem>> done);
    void editTag(const QStringList& longIds, const QString& addTag, const QString& removeTag, Callback<Unit> done);
    void markAllAsRead(const QString& stream, qint64 cutoffSecs, Callback<Unit> done);

private:
    QNetworkRequest request(const QString& path, const QUrlQuery& query) const;
    void get(const QString& path, const QUrlQuery& query, std::function<void(int status, const QByteArray& body, const QString& error)> done);
    void post(const QString& path, const QUrlQuery& form, std::function<void(int status, const QByteArray& body, const QString& error)> done);
    void withWriteToken(std::function<void(const QString& token)> use, Callback<Unit> fail);
    void postEdit(const QString& path, QUrlQuery form, Callback<Unit> done, bool retried);
    static GReaderItem parseItem(const QJsonObject& o);
    static QString classify(int status, const QByteArray& body, const QString& netError);

    QNetworkAccessManager* m_nam;
    QString m_endpoint, m_token, m_writeToken;
};

}
```

`src/core/sources/FreshRssClient.cpp`:
```cpp
#include "FreshRssClient.h"
#include "Log.h"
#include "Version.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QUrlQuery>

namespace rill {

namespace {
const QString kBase = QStringLiteral("/api/greader.php");
const QString kItemPrefix = QStringLiteral("tag:google.com,2005:reader/item/");
}

FreshRssClient::FreshRssClient(QNetworkAccessManager* nam, QObject* parent) : QObject(parent), m_nam(nam) {}

QString FreshRssClient::longItemId(const QString& id) {
    if (id.startsWith(kItemPrefix)) return id;
    bool ok = false;
    const quint64 n = id.toULongLong(&ok, 10);
    if (!ok) return id;
    return kItemPrefix + QStringLiteral("%1").arg(n, 16, 16, QChar('0'));
}

QString FreshRssClient::shortItemId(const QString& longId) {
    if (!longId.startsWith(kItemPrefix)) return longId;
    return QString::number(longId.mid(kItemPrefix.size()).toULongLong(nullptr, 16));
}

QNetworkRequest FreshRssClient::request(const QString& path, const QUrlQuery& query) const {
    QUrl url(m_endpoint + kBase + path);
    url.setQuery(query);
    QNetworkRequest req(url);
    req.setTransferTimeout(20000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Rill/%1").arg(version()));
    if (!m_token.isEmpty()) req.setRawHeader("Authorization", ("GoogleLogin auth=" + m_token).toUtf8());
    return req;
}

QString FreshRssClient::classify(int status, const QByteArray& body, const QString& netError) {
    if (status == 401 || status == 403) return "auth: " + (body.isEmpty() ? QStringLiteral("unauthorized") : QString::fromUtf8(body.left(120)).trimmed());
    if (status >= 400) return QStringLiteral("http %1: %2").arg(status).arg(QString::fromUtf8(body.left(120)).trimmed());
    if (status == 0) return netError.isEmpty() ? QStringLiteral("network error") : netError;
    return {};
}

void FreshRssClient::get(const QString& path, const QUrlQuery& query, std::function<void(int, const QByteArray&, const QString&)> done) {
    QNetworkReply* reply = m_nam->get(request(path, query));
    connect(reply, &QNetworkReply::finished, this, [reply, done = std::move(done)] {
        reply->deleteLater();
        done(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), reply->readAll(),
             reply->error() != QNetworkReply::NoError ? reply->errorString() : QString());
    });
}

void FreshRssClient::post(const QString& path, const QUrlQuery& form, std::function<void(int, const QByteArray&, const QString&)> done) {
    QNetworkRequest req = request(path, {});
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/x-www-form-urlencoded");
    QNetworkReply* reply = m_nam->post(req, form.toString(QUrl::FullyEncoded).toUtf8());
    connect(reply, &QNetworkReply::finished, this, [reply, done = std::move(done)] {
        reply->deleteLater();
        done(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), reply->readAll(),
             reply->error() != QNetworkReply::NoError ? reply->errorString() : QString());
    });
}

void FreshRssClient::login(const QString& email, const QString& password, Callback<QString> done) {
    QUrlQuery form;
    form.addQueryItem("Email", QUrl::toPercentEncoding(email));
    form.addQueryItem("Passwd", QUrl::toPercentEncoding(password));
    const QString saved = m_token;
    m_token.clear();
    post("/accounts/ClientLogin", form, [this, saved, done](int status, const QByteArray& body, const QString& err) {
        const QString problem = classify(status, body, err);
        if (!problem.isEmpty()) { m_token = saved; done(Result<QString>::failure(problem)); return; }
        for (const auto& line : body.split('\n')) {
            if (line.startsWith("Auth=")) { m_token = QString::fromUtf8(line.mid(5)).trimmed(); m_writeToken.clear(); done(Result<QString>::success(m_token)); return; }
        }
        m_token = saved;
        done(Result<QString>::failure("auth: no token in response"));
    });
}

void FreshRssClient::subscriptionList(Callback<QList<GReaderSubscription>> done) {
    QUrlQuery q; q.addQueryItem("output", "json");
    get("/reader/api/0/subscription/list", q, [done](int status, const QByteArray& body, const QString& err) {
        const QString problem = classify(status, body, err);
        if (!problem.isEmpty()) { done(Result<QList<GReaderSubscription>>::failure(problem)); return; }
        QList<GReaderSubscription> out;
        for (const auto v : QJsonDocument::fromJson(body).object().value("subscriptions").toArray()) {
            const auto o = v.toObject();
            GReaderSubscription s;
            s.id = o.value("id").toString(); s.title = o.value("title").toString(); s.url = o.value("url").toString(); s.htmlUrl = o.value("htmlUrl").toString();
            for (const auto c : o.value("categories").toArray()) s.categories << qMakePair(c.toObject().value("id").toString(), c.toObject().value("label").toString());
            out << s;
        }
        done(Result<QList<GReaderSubscription>>::success(out));
    });
}

void FreshRssClient::streamItemIds(const QString& stream, const QString& excludeTag, int n, Callback<QStringList> done) {
    QUrlQuery q; q.addQueryItem("s", stream); if (!excludeTag.isEmpty()) q.addQueryItem("xt", excludeTag); q.addQueryItem("n", QString::number(n)); q.addQueryItem("output", "json");
    get("/reader/api/0/stream/items/ids", q, [done](int status, const QByteArray& body, const QString& err) {
        const QString problem = classify(status, body, err);
        if (!problem.isEmpty()) { done(Result<QStringList>::failure(problem)); return; }
        QStringList ids;
        for (const auto v : QJsonDocument::fromJson(body).object().value("itemRefs").toArray()) ids << longItemId(v.toObject().value("id").toVariant().toString());
        done(Result<QStringList>::success(ids));
    });
}

GReaderItem FreshRssClient::parseItem(const QJsonObject& o) {
    GReaderItem it;
    it.id = longItemId(o.value("id").toString());
    it.title = o.value("title").toString();
    it.author = o.value("author").toString();
    it.published = o.value("published").toVariant().toLongLong();
    const auto canonical = o.value("canonical").toArray(), alternate = o.value("alternate").toArray();
    if (!canonical.isEmpty()) it.url = canonical.first().toObject().value("href").toString();
    if (it.url.isEmpty() && !alternate.isEmpty()) it.url = alternate.first().toObject().value("href").toString();
    it.contentHtml = o.value("content").toObject().value("content").toString();
    if (it.contentHtml.isEmpty()) it.contentHtml = o.value("summary").toObject().value("content").toString();
    it.feedStreamId = o.value("origin").toObject().value("streamId").toString();
    for (const auto c : o.value("categories").toArray()) it.categories << c.toString();
    return it;
}

void FreshRssClient::streamContents(const QString& stream, qint64 olderThan, int n, const QString& continuation, Callback<GReaderContents> done) {
    QUrlQuery q; if (olderThan > 0) q.addQueryItem("ot", QString::number(olderThan)); q.addQueryItem("n", QString::number(n));
    if (!continuation.isEmpty()) q.addQueryItem("c", continuation); q.addQueryItem("output", "json");
    get("/reader/api/0/stream/contents/" + stream, q, [done](int status, const QByteArray& body, const QString& err) {
        const QString problem = classify(status, body, err);
        if (!problem.isEmpty()) { done(Result<GReaderContents>::failure(problem)); return; }
        const auto root = QJsonDocument::fromJson(body).object();
        GReaderContents out;
        for (const auto v : root.value("items").toArray()) out.items << parseItem(v.toObject());
        out.continuation = root.value("continuation").toString();
        done(Result<GReaderContents>::success(out));
    });
}

void FreshRssClient::itemContents(const QStringList& longIds, Callback<QList<GReaderItem>> done) {
    auto acc = std::make_shared<QList<GReaderItem>>();
    auto remaining = std::make_shared<QStringList>(longIds);
    auto step = std::make_shared<std::function<void()>>();
    *step = [this, acc, remaining, step, done]() {
        if (remaining->isEmpty()) { done(Result<QList<GReaderItem>>::success(*acc)); return; }
        const QStringList batch = remaining->mid(0, 100);
        remaining->erase(remaining->begin(), remaining->begin() + batch.size());
        QUrlQuery form; for (const auto& id : batch) form.addQueryItem("i", id);
        QUrlQuery q; q.addQueryItem("output", "json");
        QNetworkRequest req = request("/reader/api/0/stream/items/contents", q);
        req.setHeader(QNetworkRequest::ContentTypeHeader, "application/x-www-form-urlencoded");
        QNetworkReply* reply = m_nam->post(req, form.toString(QUrl::FullyEncoded).toUtf8());
        connect(reply, &QNetworkReply::finished, this, [reply, acc, step, done] {
            reply->deleteLater();
            const QByteArray body = reply->readAll();
            const QString problem = classify(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), body,
                                             reply->error() != QNetworkReply::NoError ? reply->errorString() : QString());
            if (!problem.isEmpty()) { done(Result<QList<GReaderItem>>::failure(problem)); return; }
            for (const auto v : QJsonDocument::fromJson(body).object().value("items").toArray()) acc->append(parseItem(v.toObject()));
            (*step)();
        });
    };
    (*step)();
}

void FreshRssClient::withWriteToken(std::function<void(const QString&)> use, Callback<Unit> fail) {
    if (!m_writeToken.isEmpty()) { use(m_writeToken); return; }
    get("/reader/api/0/token", {}, [this, use, fail](int status, const QByteArray& body, const QString& err) {
        const QString problem = classify(status, body, err);
        if (!problem.isEmpty()) { fail(Result<Unit>::failure(problem)); return; }
        m_writeToken = QString::fromUtf8(body).trimmed();
        use(m_writeToken);
    });
}

void FreshRssClient::postEdit(const QString& path, QUrlQuery form, Callback<Unit> done, bool retried) {
    withWriteToken([this, path, form, done, retried](const QString& token) mutable {
        form.removeAllQueryItems("T");
        form.addQueryItem("T", token);
        post(path, form, [this, path, form, done, retried](int status, const QByteArray& body, const QString& err) {
            if (status == 401 && !retried) { m_writeToken.clear(); postEdit(path, form, done, true); return; }
            const QString problem = classify(status, body, err);
            if (!problem.isEmpty()) { done(Result<Unit>::failure(problem)); return; }
            done(Result<Unit>::success(Unit{}));
        });
    }, done);
}

void FreshRssClient::editTag(const QStringList& longIds, const QString& addTag, const QString& removeTag, Callback<Unit> done) {
    QUrlQuery form;
    for (const auto& id : longIds) form.addQueryItem("i", id);
    if (!addTag.isEmpty()) form.addQueryItem("a", addTag);
    if (!removeTag.isEmpty()) form.addQueryItem("r", removeTag);
    postEdit("/reader/api/0/edit-tag", form, std::move(done), false);
}

void FreshRssClient::markAllAsRead(const QString& stream, qint64 cutoffSecs, Callback<Unit> done) {
    QUrlQuery form;
    form.addQueryItem("s", stream);
    form.addQueryItem("ts", QString::number(cutoffSecs) + "000000");
    postEdit("/reader/api/0/mark-all-as-read", form, std::move(done), false);
}

}
```
Note on the `retried` 401 path: `withWriteToken`'s own failure (a 401 on `/token`) resolves `auth:` through `classify`, which is what the queue keys on. `QUrlQuery` percent-encodes `@` in `Email`; FreshRSS accepts either form. Add `sources/FreshRssClient.h sources/FreshRssClient.cpp` to `rillcore`.

- [ ] **Step 4: Build and run**

`cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug && cmake --build build && QT_FORCE_STDERR_LOGGING=1 ctest --test-dir build --output-on-failure -R tst_freshrssclient`. Expected: 7 slots pass. If `streamContentsSinceAndBatches` sees 4 requests instead of 3, the batch loop is not consuming 100 ids per request.

- [ ] **Step 5: Commit**

`git add -A && git commit -m "feat(freshrss): Google Reader API client with a fake server for tests"`

---

### Task 3: FreshRssSource — the `Source` implementation, tested end to end through SyncEngine

**Files:**
- Create: `src/core/sources/FreshRssSource.h`, `src/core/sources/FreshRssSource.cpp`, `tests/core/tst_freshrsssource.cpp`
- Modify: `src/core/CMakeLists.txt`, `tests/core/CMakeLists.txt`

**Interfaces:**
- Produces:
  ```cpp
  class FreshRssSource : public Source {
    FreshRssSource(QNetworkAccessManager* nam, const AccountRecord& account,
                   const QList<FeedRecord>& feeds, const QList<FolderRecord>& folders, QObject* parent = nullptr);
        // feeds/folders: the account's current rows, used to map local ids to remote stream ids for mark_all_read
    // Source overrides:
    //   fetchSubscriptions → authoritative snapshot: folders from categories (remoteId = category id, title = label),
    //                        feeds (remoteId = subscription id, url, siteUrl = htmlUrl, title), feedFolderRemoteIds = first category
    //   fetchItems → cursor.lastSyncAt == 0: unread ids ∪ starred ids → itemContents, plus streamContents(ot = now − 30 d);
    //                otherwise streamContents(ot = lastSyncAt − 300) following `continuation` up to 10 pages;
    //                items become ArticleRecord{remoteId = guid = long id, url, title ("(untitled)" fallback), author,
    //                contentHtml, summary via HtmlText::summary, publishedAt, isRead/isStarred from categories, feedRemoteId = origin stream}
    //   fetchStateIds → available = true with unread and starred id sets
    //   pushAction → read/unread/star/unstar: editTag on the article's remoteId; mark_all_read: markAllAsRead(stream, cutoff)
    //                where stream = feed remoteId / folder remoteId / "user/-/state/com.google/reading-list" for "all"
    //   supportsMarkAllRead → true
    void setClock(std::function<qint64()> now);   // tests
  };
  ```
  Errors from the client pass through unchanged, so `auth:` reaches the engine and the queue.

- [ ] **Step 1: Write the failing end-to-end tests**

`tests/core/tst_freshrsssource.cpp`:
```cpp
#include <QtTest>
#include <QNetworkAccessManager>
#include "store/Store.h"
#include "sync/SyncEngine.h"
#include "sources/FreshRssSource.h"
#include "FakeGReaderServer.h"

using namespace rill;

#define RUN_AND_WAIT(engine, call) \
    do { QSignalSpy done_(&(engine), &SyncEngine::finished); call; \
         QTRY_VERIFY_WITH_TIMEOUT(done_.count() == 1, 15000); } while (0)

class tst_freshrsssource : public QObject {
    Q_OBJECT
    QNetworkAccessManager nam;
    static constexpr qint64 kNow = 1'800'000'000;

    struct Env {
        FakeGReaderServer srv;
        Store store;
        bool opened = store.open(":memory:");
        SyncEngine engine{store};
        qint64 acc = 0;
        Env(QNetworkAccessManager* nam) {
            AccountRecord a; a.kind = "freshrss"; a.name = "FR"; a.endpoint = srv.baseUrl(); a.username = "me@example.com"; a.authToken = "AUTHTOKEN";
            acc = store.addAccount(a);
            engine.setClock([] { return kNow; });
            engine.setSourceFactory([this, nam](const AccountRecord& account, QObject* parent) -> Source* {
                if (account.kind != "freshrss") return nullptr;
                auto* src = new FreshRssSource(nam, account, store.feeds(account.id), store.folders(account.id), parent);
                src->setClock([] { return kNow; });
                return src;
            });
        }
    };
    static FakeGReaderServer::Item item(const QString& hex, const QString& title, qint64 published, bool read = false, bool star = false, const QString& stream = "feed/https://site/feed") {
        FakeGReaderServer::Item it; it.longId = "tag:google.com,2005:reader/item/" + hex; it.title = title; it.url = "https://site/" + title;
        it.author = "A"; it.content = "<p>" + title + "</p>"; it.feedStreamId = stream; it.published = published; it.read = read; it.starred = star; return it;
    }
    static void seedServer(FakeGReaderServer& srv) {
        srv.subscriptions << FakeGReaderServer::Subscription{"feed/https://site/feed", "Site", "https://site/feed", "https://site/", {{"user/-/label/News", "News"}}}
                          << FakeGReaderServer::Subscription{"feed/https://other/feed", "Other", "https://other/feed", "https://other/", {}};
        srv.items << item("0000000000000001", "one", kNow - 100)
                  << item("0000000000000002", "two", kNow - 200, true, true)
                  << item("0000000000000003", "three", kNow - 40 * 86400, true, false)      // old and read: outside first-sync window
                  << item("0000000000000004", "four", kNow - 300, false, false, "feed/https://other/feed");
    }
private slots:
    void firstSyncPopulatesEverything() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QCOMPARE(e.store.account(e.acc)->lastError, QString());
        const auto folders = e.store.folders(e.acc);
        QCOMPARE(folders.size(), 1); QCOMPARE(folders[0].title, "News"); QCOMPARE(folders[0].remoteId, "user/-/label/News");
        const auto feeds = e.store.feeds(e.acc);
        QCOMPARE(feeds.size(), 2);
        const auto site = *std::find_if(feeds.begin(), feeds.end(), [](const FeedRecord& f) { return f.url == "https://site/feed"; });
        QCOMPARE(site.remoteId, "feed/https://site/feed"); QCOMPARE(site.title, "Site"); QCOMPARE(site.siteUrl, "https://site/"); QCOMPARE(*site.folderId, folders[0].id);
        const auto all = e.store.articles({ViewKind::All});
        QCOMPARE(all.size(), 3);                                          // one, two, four; "three" is old and read
        const auto two = *e.store.articleByRemoteId("tag:google.com,2005:reader/item/0000000000000002");
        QVERIFY(two.isRead); QVERIFY(two.isStarred); QCOMPARE(two.feedId, site.id); QCOMPARE(two.contentHtml, "<p>two</p>"); QCOMPARE(two.publishedAt, kNow - 200);
        QCOMPARE(e.store.unreadCounts().perAccount.value(e.acc), 2);
        QCOMPARE(e.store.account(e.acc)->lastSyncAt, kNow);
    }
    void incrementalSyncPullsNewAndReconcilesFlags() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        const int before = e.srv.requests().size();
        e.srv.items << item("0000000000000005", "five", kNow + 10);
        e.srv.items[0].read = true;                                        // "one" read elsewhere
        e.srv.items[1].starred = false;                                     // "two" unstarred elsewhere
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QVERIFY(e.store.articleByRemoteId("tag:google.com,2005:reader/item/0000000000000005").has_value());
        QVERIFY(e.store.articleByRemoteId("tag:google.com,2005:reader/item/0000000000000001")->isRead);
        QVERIFY(!e.store.articleByRemoteId("tag:google.com,2005:reader/item/0000000000000002")->isStarred);
        bool usedOt = false;
        for (int i = before; i < e.srv.requests().size(); ++i) if (e.srv.requests()[i].path.contains("stream/contents") && e.srv.requests()[i].query.contains("ot=")) usedOt = true;
        QVERIFY(usedOt);
    }
    void pushesQueuedActionsBeforeFetching() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        const auto one = *e.store.articleByRemoteId("tag:google.com,2005:reader/item/0000000000000001");
        e.store.setRead(one.id, true);
        e.engine.queue().record(e.acc, one.id, "read", kNow);
        const auto site = *std::find_if(e.store.feeds(e.acc).begin(), e.store.feeds(e.acc).end(), [](const FeedRecord& f) { return f.url == "https://site/feed"; });
        e.engine.queue().recordMarkAllRead(e.acc, "feed:" + QString::number(site.id), kNow - 50, kNow);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QVERIFY(e.srv.editCalls.contains("add:user/-/state/com.google/read|tag:google.com,2005:reader/item/0000000000000001"));
        QCOMPARE(e.srv.markAllCalls.size(), 1);
        QVERIFY(e.srv.markAllCalls[0].startsWith("feed/https://site/feed|"));
        QCOMPARE(e.store.pendingActionCount(), 0);
        QVERIFY(e.store.articleByRemoteId("tag:google.com,2005:reader/item/0000000000000001")->isRead);   // server agreed
    }
    void authFailureSurfacesAndKeepsQueue() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        e.srv.validToken = "ROTATED";                                        // our stored token is now stale
        const auto one = *e.store.articleByRemoteId("tag:google.com,2005:reader/item/0000000000000001");
        e.engine.queue().record(e.acc, one.id, "star", kNow);
        QSignalSpy finished(&e.engine, &SyncEngine::accountFinished);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QCOMPARE(finished.count(), 1);
        QVERIFY(finished[0][1].toString().startsWith("auth:"));
        QVERIFY(e.store.account(e.acc)->lastError.startsWith("auth:"));
        QCOMPARE(e.store.pendingActionCount(), 1);                         // kept for after re-login
        QCOMPARE(e.store.pendingActions(e.acc)[0].attempts, 1);
    }
    void folderScopeMapsToLabelStream() {
        Env e(&nam); seedServer(e.srv);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        const qint64 folderId = e.store.folders(e.acc)[0].id;
        e.engine.queue().recordMarkAllRead(e.acc, "folder:" + QString::number(folderId), kNow, kNow);
        RUN_AND_WAIT(e.engine, e.engine.refreshAll(true));
        QCOMPARE(e.srv.markAllCalls.size(), 1);
        QVERIFY(e.srv.markAllCalls[0].startsWith("user/-/label/News|"));
    }
};
QTEST_GUILESS_MAIN(tst_freshrsssource)
#include "tst_freshrsssource.moc"
```
Register: `rill_add_test(tst_freshrsssource FakeHttpServer.h FakeHttpServer.cpp FakeGReaderServer.h FakeGReaderServer.cpp)`.

- [ ] **Step 2: Build and confirm failure**

Expected: `sources/FreshRssSource.h: No such file`.

- [ ] **Step 3: Implement**

`src/core/sources/FreshRssSource.h`:
```cpp
#pragma once
#include <QHash>
#include <functional>
#include "FreshRssClient.h"
#include "Source.h"

namespace rill {

class FreshRssSource : public Source {
    Q_OBJECT
public:
    FreshRssSource(QNetworkAccessManager* nam, const AccountRecord& account,
                   const QList<FeedRecord>& feeds, const QList<FolderRecord>& folders, QObject* parent = nullptr);
    void setClock(std::function<qint64()> now) { m_now = std::move(now); }

    void fetchSubscriptions(const QList<FeedRecord>& current, Callback<SubscriptionSnapshot> done) override;
    void fetchItems(const QList<FeedRecord>& feeds, const SyncCursor& cursor, Callback<ItemBatch> done) override;
    void fetchStateIds(Callback<StateSnapshot> done) override;
    void pushAction(const PendingAction& action, const std::optional<ArticleRecord>& article, Callback<Unit> done) override;
    bool supportsMarkAllRead() const override { return true; }

    static ArticleRecord toArticle(const GReaderItem& item, qint64 now);

private:
    void fetchInitial(Callback<ItemBatch> done);
    void fetchIncremental(qint64 since, Callback<ItemBatch> done);
    void fetchPages(qint64 since, const QString& continuation, int page, std::shared_ptr<QList<GReaderItem>> acc, Callback<ItemBatch> done);
    static ItemBatch batchFrom(const QList<GReaderItem>& items, qint64 now);

    FreshRssClient m_client;
    QHash<qint64, QString> m_feedStreams, m_folderStreams;
    std::function<qint64()> m_now;
};

}
```

`src/core/sources/FreshRssSource.cpp`:
```cpp
#include "FreshRssSource.h"
#include "Log.h"
#include "parse/HtmlText.h"
#include <QDateTime>
#include <QSet>

namespace rill {

namespace {
const QString kReadingList = QStringLiteral("user/-/state/com.google/reading-list");
const QString kRead = QStringLiteral("user/-/state/com.google/read");
const QString kStarred = QStringLiteral("user/-/state/com.google/starred");
constexpr int kPageSize = 500;
constexpr int kMaxPages = 10;
}

FreshRssSource::FreshRssSource(QNetworkAccessManager* nam, const AccountRecord& account,
                               const QList<FeedRecord>& feeds, const QList<FolderRecord>& folders, QObject* parent)
    : Source(parent), m_client(nam, this) {
    m_client.setEndpoint(account.endpoint);
    m_client.setAuthToken(account.authToken);
    for (const auto& f : feeds) m_feedStreams[f.id] = f.remoteId;
    for (const auto& f : folders) m_folderStreams[f.id] = f.remoteId;
    m_now = [] { return QDateTime::currentSecsSinceEpoch(); };
}

void FreshRssSource::fetchSubscriptions(const QList<FeedRecord>&, Callback<SubscriptionSnapshot> done) {
    m_client.subscriptionList([done](Result<QList<GReaderSubscription>> r) {
        if (!r.ok) { done(Result<SubscriptionSnapshot>::failure(r.error)); return; }
        SubscriptionSnapshot snap;
        snap.authoritative = true;
        QSet<QString> seenFolders;
        for (const auto& s : r.value) {
            FeedRecord f;
            f.remoteId = s.id; f.url = s.url.isEmpty() ? s.id.mid(5) : s.url; f.siteUrl = s.htmlUrl; f.title = s.title;
            snap.feeds << f;
            if (!s.categories.isEmpty()) {
                const auto& cat = s.categories.first();
                snap.feedFolderRemoteIds[s.id] = cat.first;
                if (!seenFolders.contains(cat.first)) { seenFolders.insert(cat.first); FolderRecord fr; fr.remoteId = cat.first; fr.title = cat.second; snap.folders << fr; }
            }
        }
        done(Result<SubscriptionSnapshot>::success(snap));
    });
}

ArticleRecord FreshRssSource::toArticle(const GReaderItem& item, qint64 now) {
    ArticleRecord a;
    a.remoteId = item.id; a.guid = item.id; a.url = item.url; a.author = item.author;
    a.title = item.title.isEmpty() ? QStringLiteral("(untitled)") : HtmlText::toPlainText(item.title);
    a.contentHtml = item.contentHtml;
    a.summary = HtmlText::summary(item.contentHtml);
    a.publishedAt = item.published > 0 ? item.published : now;
    a.fetchedAt = now;
    a.isRead = item.categories.contains(kRead);
    a.isStarred = item.categories.contains(kStarred);
    a.feedRemoteId = item.feedStreamId;
    return a;
}

ItemBatch FreshRssSource::batchFrom(const QList<GReaderItem>& items, qint64 now) {
    ItemBatch batch;
    QSet<QString> seen;
    for (const auto& it : items) { if (seen.contains(it.id)) continue; seen.insert(it.id); batch.remoteArticles << toArticle(it, now); }
    return batch;
}

void FreshRssSource::fetchItems(const QList<FeedRecord>&, const SyncCursor& cursor, Callback<ItemBatch> done) {
    if (cursor.lastSyncAt == 0) fetchInitial(std::move(done));
    else fetchIncremental(cursor.lastSyncAt - 300, std::move(done));
}

void FreshRssSource::fetchInitial(Callback<ItemBatch> done) {
    const qint64 now = m_now();
    m_client.streamItemIds(kReadingList, kRead, 10000, [this, now, done](Result<QStringList> unread) {
        if (!unread.ok) { done(Result<ItemBatch>::failure(unread.error)); return; }
        m_client.streamItemIds(kStarred, QString(), 10000, [this, now, done, unreadIds = unread.value](Result<QStringList> starred) {
            if (!starred.ok) { done(Result<ItemBatch>::failure(starred.error)); return; }
            QStringList ids = unreadIds;
            for (const auto& id : starred.value) if (!ids.contains(id)) ids << id;
            m_client.itemContents(ids, [this, now, done](Result<QList<GReaderItem>> contents) {
                if (!contents.ok) { done(Result<ItemBatch>::failure(contents.error)); return; }
                auto acc = std::make_shared<QList<GReaderItem>>(contents.value);
                fetchPages(now - 30 * 86400, QString(), 0, acc, std::move(done));
            });
        });
    });
}

void FreshRssSource::fetchIncremental(qint64 since, Callback<ItemBatch> done) {
    fetchPages(since, QString(), 0, std::make_shared<QList<GReaderItem>>(), std::move(done));
}

void FreshRssSource::fetchPages(qint64 since, const QString& continuation, int page, std::shared_ptr<QList<GReaderItem>> acc, Callback<ItemBatch> done) {
    m_client.streamContents(kReadingList, since, kPageSize, continuation, [this, since, page, acc, done](Result<GReaderContents> r) {
        if (!r.ok) { done(Result<ItemBatch>::failure(r.error)); return; }
        acc->append(r.value.items);
        if (!r.value.continuation.isEmpty() && page + 1 < kMaxPages) { fetchPages(since, r.value.continuation, page + 1, acc, std::move(done)); return; }
        done(Result<ItemBatch>::success(batchFrom(*acc, m_now())));
    });
}

void FreshRssSource::fetchStateIds(Callback<StateSnapshot> done) {
    m_client.streamItemIds(kReadingList, kRead, 10000, [this, done](Result<QStringList> unread) {
        if (!unread.ok) { done(Result<StateSnapshot>::failure(unread.error)); return; }
        m_client.streamItemIds(kStarred, QString(), 10000, [done, unreadIds = unread.value](Result<QStringList> starred) {
            if (!starred.ok) { done(Result<StateSnapshot>::failure(starred.error)); return; }
            StateSnapshot s;
            s.available = true;
            for (const auto& id : unreadIds) s.unreadRemoteIds.insert(id);
            for (const auto& id : starred.value) s.starredRemoteIds.insert(id);
            done(Result<StateSnapshot>::success(s));
        });
    });
}

void FreshRssSource::pushAction(const PendingAction& action, const std::optional<ArticleRecord>& article, Callback<Unit> done) {
    if (action.action == "mark_all_read") {
        const QStringList parts = action.scope.split('|');
        const QString scope = parts.value(0);
        const qint64 cutoff = parts.value(1).toLongLong();
        QString stream = kReadingList;
        if (scope.startsWith("feed:")) stream = m_feedStreams.value(scope.mid(5).toLongLong());
        else if (scope.startsWith("folder:")) stream = m_folderStreams.value(scope.mid(7).toLongLong());
        if (stream.isEmpty()) { done(Result<Unit>::failure("unknown mark-all-read scope " + scope)); return; }
        m_client.markAllAsRead(stream, cutoff > 0 ? cutoff : m_now(), std::move(done));
        return;
    }
    if (!article || article->remoteId.isEmpty()) { done(Result<Unit>::success(Unit{})); return; }   // nothing to push for local-only rows
    QString add, remove;
    if (action.action == "read") add = kRead;
    else if (action.action == "unread") remove = kRead;
    else if (action.action == "star") add = kStarred;
    else if (action.action == "unstar") remove = kStarred;
    else { done(Result<Unit>::failure("unknown action " + action.action)); return; }
    m_client.editTag({article->remoteId}, add, remove, std::move(done));
}

}
```
Add `sources/FreshRssSource.h sources/FreshRssSource.cpp` to `rillcore`.

- [ ] **Step 4: Build and run**

`cmake --build build && QT_FORCE_STDERR_LOGGING=1 ctest --test-dir build --output-on-failure -R 'tst_freshrss'`. Expected: both suites pass. If `firstSyncPopulatesEverything` finds 4 articles, the fake server's `stream/contents` `ot` filter or the 30-day window is off; "three" must be excluded because it is read, unstarred and 40 days old.

- [ ] **Step 5: Commit**

`git add -A && git commit -m "feat(freshrss): FreshRssSource with first/incremental sync, state reconciliation and action push"`

---

### Task 4: Account management — controller, factory, dialog, banner, settings rows

**Files:**
- Create: `src/app/qml/FreshRssDialog.qml`, `src/app/qml/Banner.qml`
- Modify: `src/app/AppController.h`, `src/app/AppController.cpp`, `src/app/main.cpp`, `src/app/qml/SettingsPage.qml`, `src/app/qml/Main.qml`, `src/app/qml/CMakeLists.txt`, `tests/app/tst_appcontroller.cpp`, `tests/app/CMakeLists.txt`

**Interfaces:**
- Produces on `AppController`:
  ```cpp
  Q_INVOKABLE void addFreshRssAccount(const QString& name, const QString& endpoint, const QString& email, const QString& password);
      // async login; success → addAccount(kind "freshrss", endpoint, username = email, authToken) + toast + refreshAll; failure → accountSetupFailed(message)
  Q_INVOKABLE void reloginAccount(qint64 accountId, const QString& password);   // async; success → setAccountAuthToken + clear error + refreshAll; failure → accountSetupFailed
  Q_INVOKABLE bool removeAccount(qint64 accountId);                              // refuses local/readlater
  Q_INVOKABLE QVariantMap accountDetails(qint64 accountId);                      // id,name,kind,endpoint,username,lastError,lastSyncAt,needsLogin
  signals: void accountSetupFailed(const QString& message); void accountSetupSucceeded(qint64 accountId);
           void authRequired(qint64 accountId, const QString& name);            // emitted when a sync ends with an "auth:" error
  ```
  `main.cpp`'s factory returns `new FreshRssSource(&nam, a, store.feeds(a.id), store.folders(a.id), parent)` for `freshrss` accounts.
  QML: `Banner { property string text; property string actionLabel; signal actionTriggered(); function show(text, action); function hide() }` at the top of the window, non-modal, slides down 220 ms; `FreshRssDialog` (name, server URL, email, password; "Test & add"; a `relogin` mode with only the password) used from Settings and from the banner's "Sign in again"; Settings › Accounts gets an "Add FreshRSS account…" row and a remove button on freshrss rows.

- [ ] **Step 1: Write the failing tests**

Append to `tests/app/tst_appcontroller.cpp` (add `#include "../core/FakeGReaderServer.h"` and link the fake server sources in CMake):
```cpp
    void addFreshRssAccountStoresTokenNotPassword() {
        Env e;
        FakeGReaderServer srv;
        QSignalSpy ok(&e.c, &AppController::accountSetupSucceeded);
        QSignalSpy failed(&e.c, &AppController::accountSetupFailed);
        e.c.addFreshRssAccount("My FreshRSS", srv.baseUrl(), "me@example.com", "secret");
        QTRY_COMPARE_WITH_TIMEOUT(ok.count(), 1, 5000);
        const auto acc = e.store.accountByKind("freshrss");
        QVERIFY(acc.has_value());
        QCOMPARE(acc->name, "My FreshRSS"); QCOMPARE(acc->endpoint, srv.baseUrl()); QCOMPARE(acc->username, "me@example.com"); QCOMPARE(acc->authToken, "AUTHTOKEN");
        QCOMPARE(e.c.accountDetails(acc->id).value("needsLogin").toBool(), false);
        e.c.addFreshRssAccount("Bad", srv.baseUrl(), "me@example.com", "wrong");
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 5000);
        QVERIFY(failed[0][0].toString().contains("auth"));
        QCOMPARE(e.store.accounts().size(), 3);                            // local, readlater, one freshrss
    }
    void reloginReplacesToken() {
        Env e;
        FakeGReaderServer srv;
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; a.endpoint = srv.baseUrl(); a.username = "me@example.com"; a.authToken = "STALE"; a.lastError = "auth: expired";
        const qint64 id = e.store.addAccount(a);
        QVERIFY(e.c.accountDetails(id).value("needsLogin").toBool());
        QSignalSpy ok(&e.c, &AppController::accountSetupSucceeded);
        e.c.reloginAccount(id, "secret");
        QTRY_COMPARE_WITH_TIMEOUT(ok.count(), 1, 5000);
        QCOMPARE(e.store.account(id)->authToken, "AUTHTOKEN");
        QCOMPARE(e.store.account(id)->lastError, QString());
    }
    void removeAccountRefusesBuiltIns() {
        Env e;
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 id = e.store.addAccount(a);
        QVERIFY(!e.c.removeAccount(e.local()));
        QVERIFY(!e.c.removeAccount(e.store.accountByKind("readlater")->id));
        QVERIFY(e.c.removeAccount(id));
        QVERIFY(!e.store.account(id).has_value());
    }
    void authErrorFromSyncRaisesBanner() {
        Env e;
        AccountRecord a; a.kind = "freshrss"; a.name = "FR"; const qint64 id = e.store.addAccount(a);
        e.engine.setSourceFactory([](const AccountRecord& acc, QObject* parent) -> Source* {
            if (acc.kind != "freshrss") return nullptr;
            auto* src = new FakeSource(parent);
            src->itemsError = "auth: token expired";
            return src;
        });
        QSignalSpy auth(&e.c, &AppController::authRequired);
        QSignalSpy done(&e.engine, &SyncEngine::finished);
        e.engine.refreshAll(true);
        QTRY_VERIFY(done.count() == 1);
        QCOMPARE(auth.count(), 1);
        QCOMPARE(auth[0][0].toLongLong(), id);
        QCOMPARE(auth[0][1].toString(), "FR");
        QVERIFY(e.c.accountDetails(id).value("needsLogin").toBool());
    }
```
Add `#include "../core/FakeSource.h"` and `#include "sources/Source.h"`; in `tests/app/CMakeLists.txt` change the `tst_appcontroller` executable sources to `tst_appcontroller.cpp ../core/FakeHttpServer.h ../core/FakeHttpServer.cpp ../core/FakeGReaderServer.h ../core/FakeGReaderServer.cpp ../core/FakeSource.h`.

- [ ] **Step 2: Build and confirm failure**

Expected: compile errors for the new controller members.

- [ ] **Step 3: Implement the controller and factory**

`AppController.h`: add the invokables and signals from the interface block, plus `#include "sources/FreshRssClient.h"` and a private `void finishLogin(qint64 accountId, const AccountRecord& pending, bool creating, rill::Result<QString> r);` is not needed — implement inline with lambdas as below. Add private member `QNetworkAccessManager* m_nam = nullptr;` and a constructor parameter `QNetworkAccessManager* nam` (append it after `extractor`, default `nullptr`; tests pass nothing and a local manager is created lazily when null).

`AppController.cpp` additions:
```cpp
#include "sources/FreshRssClient.h"
#include <QNetworkAccessManager>

// in the constructor's accountFinished lambda, after setStatus(...):
        if (error.startsWith("auth:")) emit authRequired(accountId, name);

QNetworkAccessManager* AppController::networkManager() {
    if (!m_nam) m_nam = new QNetworkAccessManager(this);
    return m_nam;
}

void AppController::addFreshRssAccount(const QString& name, const QString& endpoint, const QString& email, const QString& password) {
    auto* client = new FreshRssClient(networkManager(), this);
    client->setEndpoint(endpoint.trimmed());
    client->login(email.trimmed(), password, [this, client, name, endpoint, email](Result<QString> r) {
        client->deleteLater();
        if (!r.ok) { emit accountSetupFailed(r.error); return; }
        AccountRecord a; a.kind = "freshrss"; a.name = name.trimmed().isEmpty() ? QStringLiteral("FreshRSS") : name.trimmed();
        a.endpoint = endpoint.trimmed(); while (a.endpoint.endsWith('/')) a.endpoint.chop(1);
        a.username = email.trimmed(); a.authToken = r.value;
        const qint64 id = m_store.addAccount(a);
        emit accountSetupSucceeded(id);
        emit toast(QStringLiteral("Signed in to %1").arg(a.name));
        m_engine.refreshAll(true);
    });
}

void AppController::reloginAccount(qint64 accountId, const QString& password) {
    const auto acc = m_store.account(accountId);
    if (!acc || acc->kind != "freshrss") { emit accountSetupFailed("Not a FreshRSS account"); return; }
    auto* client = new FreshRssClient(networkManager(), this);
    client->setEndpoint(acc->endpoint);
    client->login(acc->username, password, [this, client, accountId, name = acc->name](Result<QString> r) {
        client->deleteLater();
        if (!r.ok) { emit accountSetupFailed(r.error); return; }
        m_store.setAccountAuthToken(accountId, r.value);
        m_store.setAccountSyncResult(accountId, m_store.account(accountId)->lastSyncAt, QString());
        emit accountSetupSucceeded(accountId);
        emit toast(QStringLiteral("Signed in to %1").arg(name));
        m_engine.refreshAll(true);
    });
}

bool AppController::removeAccount(qint64 accountId) {
    const auto acc = m_store.account(accountId);
    if (!acc || acc->kind == "local" || acc->kind == "readlater") return false;
    if (m_accountFilter == accountId) setAccountFilter(0);
    m_store.removeAccount(accountId);
    return true;
}

QVariantMap AppController::accountDetails(qint64 accountId) {
    const auto a = m_store.account(accountId);
    if (!a) return {};
    return {{"id", a->id}, {"name", a->name}, {"kind", a->kind}, {"endpoint", a->endpoint}, {"username", a->username},
            {"lastError", a->lastError}, {"lastSyncAt", a->lastSyncAt}, {"needsLogin", a->lastError.startsWith("auth:")}};
}
```
Declare `QNetworkAccessManager* networkManager();` privately. In `main.cpp` pass `&nam` as the new constructor argument and change the factory:
```cpp
    engine.setSourceFactory([&nam, &store](const rill::AccountRecord& a, QObject* parent) -> rill::Source* {
        if (a.kind == "local") return new rill::LocalSource(&nam, parent);
        if (a.kind == "freshrss") return new rill::FreshRssSource(&nam, a, store.feeds(a.id), store.folders(a.id), parent);
        return nullptr;
    });
```
with `#include "sources/FreshRssSource.h"`.

- [ ] **Step 4: QML — Banner, FreshRssDialog, Settings rows, Main hosting**

`src/app/qml/Banner.qml`:
```qml
import QtQuick
import Rill

// Non-modal banner under the top edge: message + one action.
Rectangle {
    id: banner
    property string text: ""
    property string actionLabel: ""
    property bool shown: false
    signal actionTriggered()
    function show(message, action) { text = message; actionLabel = action; shown = true }
    function hide() { shown = false }
    anchors { left: parent.left; right: parent.right; top: parent.top }
    height: 36
    y: shown ? 0 : -height
    visible: y > -height
    z: 40
    color: Theme.darkBackground
    Behavior on y { NumberAnimation { duration: Style.d(Style.toast); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
    Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.red }
    Text { x: 16; anchors.verticalCenter: parent.verticalCenter; width: parent.width - action.width - 90; elide: Text.ElideRight
           text: Icons.warning + "  " + banner.text; color: Theme.foreground; font.family: Theme.fontFamily; font.pixelSize: 12 }
    Rectangle {
        id: action
        anchors { right: parent.right; rightMargin: 44; verticalCenter: parent.verticalCenter }
        width: actionText.implicitWidth + 20; height: 24
        color: Theme.foreground; opacity: hover.hovered ? Style.fillSelected : Style.fillHover
        HoverHandler { id: hover }
        TapHandler { onTapped: banner.actionTriggered() }
    }
    Text { id: actionText; anchors.centerIn: action; text: banner.actionLabel; color: Theme.accent; font.family: Theme.fontFamily; font.pixelSize: 12 }
    ToolButton { anchors { right: parent.right; rightMargin: 8; verticalCenter: parent.verticalCenter }; glyph: Icons.close; label: "Dismiss"; onClicked: banner.hide() }
}
```

`src/app/qml/FreshRssDialog.qml`:
```qml
import QtQuick
import Rill

Dialog {
    id: dlg
    property int accountId: 0                    // > 0 → re-login mode
    property bool busy: false
    title: accountId > 0 ? "Sign in again" : "Add FreshRSS account"
    onOpened: {
        busy = false
        if (accountId > 0) { const d = App.accountDetails(accountId); name.text = d.name; server.text = d.endpoint; email.text = d.username; password.text = ""; password.focusInput() }
        else { name.text = ""; server.text = "https://"; email.text = ""; password.text = ""; server.focusInput() }
    }
    function submit() {
        if (busy || !password.text) return
        busy = true
        if (accountId > 0) App.reloginAccount(accountId, password.text)
        else App.addFreshRssAccount(name.text, server.text, email.text, password.text)
    }
    Connections {
        target: App
        function onAccountSetupSucceeded(id) { if (dlg.open) { dlg.busy = false; dlg.close() } }
        function onAccountSetupFailed(message) { if (dlg.open) { dlg.busy = false; error.text = message } }
    }
    TextField { id: name; width: parent.width; placeholder: "Account name"; enabled: dlg.accountId === 0; onAccepted: dlg.submit() }
    TextField { id: server; width: parent.width; placeholder: "Server URL, e.g. https://rss.example.com"; enabled: dlg.accountId === 0; onAccepted: dlg.submit() }
    TextField { id: email; width: parent.width; placeholder: "Username or email"; enabled: dlg.accountId === 0; onAccepted: dlg.submit() }
    TextField { id: password; width: parent.width; placeholder: "API password"; onAccepted: dlg.submit() }
    Text { id: error; width: parent.width; text: ""; color: Theme.red; font.family: Theme.fontFamily; font.pixelSize: 11; wrapMode: Text.WordWrap; visible: text !== "" }
    Text { width: parent.width; text: "Uses the Google Reader compatible API. Enable it in FreshRSS under Authentication and set an API password."; color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: 11; wrapMode: Text.WordWrap }
    Row {
        spacing: 8; anchors.right: parent.right
        ToolButton { glyph: Icons.close; label: "Cancel (Esc)"; onClicked: dlg.close() }
        ToolButton { glyph: dlg.busy ? Icons.refresh : Icons.check; label: dlg.busy ? "Signing in…" : "Sign in (Enter)"; active: true; enabled: !dlg.busy; onClicked: dlg.submit() }
    }
}
```
`TextField.qml` needs an `enabled` pass-through: it is a `Rectangle`, so `Item.enabled` already exists; make its `TextInput` `readOnly: !field.enabled` and dim the text colour when disabled (`color: field.enabled ? Theme.brightForeground : Theme.darkForeground`).

`SettingsPage.qml` › Accounts: replace the FreshRSS placeholder row with
```qml
                    SettingRow { label: "FreshRSS"; hint: "Sync with a FreshRSS server (Google Reader API)"
                        ToolButton { glyph: Icons.plus; label: "Add account…"; onClicked: page.addFreshRss() } }
```
and inside the per-account `SettingRow` add, after the toggle, `ToolButton { visible: model.kind === "freshrss"; glyph: Icons.trash; label: "Remove account"; onClicked: page.removeAccount(model.accountId) }` plus, when `App.accountDetails(model.accountId).needsLogin`, a `ToolButton { glyph: Icons.user; label: "Sign in again"; onClicked: page.relogin(model.accountId) }` (recompute via a local `property var details: App.accountDetails(model.accountId)` refreshed on `App.accounts` `dataChanged`/`modelReset` through a `Connections`). Add to `SettingsPage`: `signal addFreshRss()`, `signal relogin(int accountId)`, `signal removeAccount(int accountId)` implemented in `Main.qml`:
```qml
    FreshRssDialog { id: freshRss; onClosed: win.focusPane(win.focusedPane) }     // inside dialogs; include freshRss.open in dialogs.open
    Banner { id: banner; onActionTriggered: { freshRss.accountId = banner.accountId; freshRss.show(); banner.hide() } property int accountId: 0 }
    Connections { target: App; function onAuthRequired(accountId, name) { banner.accountId = accountId; banner.show("Sign-in expired for " + name, "Sign in again") } }
    Connections { target: settingsPage
        function onAddFreshRss() { freshRss.accountId = 0; freshRss.show() }
        function onRelogin(id) { freshRss.accountId = id; freshRss.show() }
        function onRemoveAccount(id) { confirm.message = "Remove this account and its articles from Rill?"; confirm.pendingRemove = id; confirm.show() } }
```
Give `ConfirmDialog` a `property int pendingRemove: 0` and extend the existing `Connections { target: confirm; function onAccepted() ... }` so that when `pendingRemove > 0` it calls `App.removeAccount(confirm.pendingRemove)` and resets it, otherwise marks all read as before. Add `Banner.qml FreshRssDialog.qml` to `QML_FILES`.

- [ ] **Step 5: Build, tests, smoke**

`cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug && cmake --build build && QT_FORCE_STDERR_LOGGING=1 ctest --test-dir build --output-on-failure`, then the standard offscreen smoke at 1400 px. Expected: all suites pass (the four new controller slots included); smoke clean.

- [ ] **Step 6: Commit**

`git add -A && git commit -m "feat(app): FreshRSS account setup, re-login banner, account removal"`

---

### Task 5: Quick Test harness over a real `App` — Main.qml layout and ArticleList tests

**Files:**
- Modify: `tests/qml/main.cpp`, `tests/qml/CMakeLists.txt`
- Create: `tests/qml/tst_main.qml`, `tests/qml/tst_articlelist.qml`

**Interfaces:**
- Consumes: `AppController(Store&, SyncEngine&, Settings&, ThemeProvider&, ReaderExtractor*, QObject*)` (extractor may be null: the reader path is not exercised here), `AppController::ensureDefaultAccounts()`, `Store::upsertFolder/upsertFeed/upsertArticles`, `Settings(path)`, `Style.modeFor(width)` (3 ≥ 1100 px, 2 ≥ 700 px, else 1), `Main.qml` state (`mode`, `accountsVisible`, `sidebarCollapsed`, `overlayOpen`, `stackDepth`, `focusedPane`, `currentArticleId`, functions `visiblePanes()`, `moveFocus(step)`, `toggleAccounts()`, `popStack()`, `showArticle(id)`), `ArticleList.qml` (`currentArticleId`, `activate(row)`, `next()`, `previous()`, `nextUnread()`, `toggleRead()`, `toggleStar()`, `clearRead()`, signal `articleActivated(id)`), `App.articles` (`count`, `articleIdAt`, `rowForArticle`, `isReadAt`, `nextUnreadRow`, `clearRead`), `App.selectView(kind, id)` with `ViewKind::All == 3`, `ViewKind::Unread == 0`.
- Produces: a harness every later QML test can rely on — a real `App` singleton over an in-memory store seeded with one folder, two feeds and five articles (see seed table), a temporary settings file, no network, no sync.

Seed data (the tests assert against these exact rows; keep them):

| feed | folder | title | published (secs) | read |
|---|---|---|---|---|
| Alpha (`https://alpha.example/feed`) | Tech | Alpha one | 1 700 000 300 | no |
| Alpha | Tech | Alpha two | 1 700 000 200 | no |
| Alpha | Tech | Alpha three | 1 700 000 100 | yes |
| Beta (`https://beta.example/feed`) | — | Beta one | 1 700 000 250 | no |
| Beta | — | Beta two | 1 700 000 050 | no |

- [ ] **Step 1: Write the failing tests**

`tests/qml/tst_main.qml`:
```qml
import QtQuick
import QtTest
import Rill

TestCase {
    id: tc
    name: "Main"
    when: windowShown
    width: 200; height: 200

    Component { id: mainComp; Main { visible: false } }

    function makeWin(w) {
        const win = createTemporaryObject(mainComp, tc, { width: w, height: 700 })
        verify(win)
        win.accountsVisible = false
        win.sidebarCollapsed = false
        win.overlayOpen = false
        win.currentArticleId = 0
        win.focusedPane = 2
        return win
    }

    function test_threePaneDefault() {
        const win = makeWin(1400)
        compare(win.mode, 3)
        compare(win.visiblePanes(), [1, 2, 3])
        compare(win.focusedPane, 2)
    }
    function test_arrowsWalkVisiblePanesAndClamp() {
        const win = makeWin(1400)
        win.moveFocus(-1); compare(win.focusedPane, 1)
        win.moveFocus(-1); compare(win.focusedPane, 1)            // accounts hidden: clamps at the sidebar
        win.moveFocus(1); win.moveFocus(1); compare(win.focusedPane, 3)
        win.moveFocus(1); compare(win.focusedPane, 3)
    }
    function test_accountsToggleShowsFirstPaneAndPersists() {
        const win = makeWin(1400)
        win.toggleAccounts()
        compare(win.visiblePanes(), [0, 1, 2, 3])
        compare(win.focusedPane, 0)
        compare(App.settings.accountsVisible, true)
        win.toggleAccounts()
        compare(win.visiblePanes(), [1, 2, 3])
        compare(App.settings.accountsVisible, false)
    }
    function test_sidebarCollapseHidesSecondPane() {
        const win = makeWin(1400)
        win.sidebarCollapsed = true
        compare(win.visiblePanes(), [2, 3])
        compare(App.settings.sidebarCollapsed, true)
        win.sidebarCollapsed = false
    }
    function test_overlayModeSlidesSidebarInFromTheLeft() {
        const win = makeWin(900)
        compare(win.mode, 2)
        compare(win.visiblePanes(), [2, 3])
        win.moveFocus(-1)
        verify(win.overlayOpen); compare(win.focusedPane, 1)
        win.moveFocus(1)
        verify(!win.overlayOpen); compare(win.focusedPane, 2)
        win.moveFocus(-1); verify(win.overlayOpen)
        verify(win.popStack()); verify(!win.overlayOpen)
    }
    function test_stackModePushesAndPops() {
        const win = makeWin(600)
        compare(win.mode, 1)
        compare(win.visiblePanes(), [2])
        win.showArticle(App.articles.articleIdAt(0))
        compare(win.visiblePanes(), [3]); compare(win.focusedPane, 3)
        verify(win.popStack()); compare(win.visiblePanes(), [2])
        verify(win.popStack()); compare(win.visiblePanes(), [1])
        verify(win.popStack()); compare(win.visiblePanes(), [1])   // accounts hidden: bottom of the stack
    }
    function test_resizeAcrossBoundaryReflows() {
        const win = makeWin(1400)
        win.width = 900; compare(win.mode, 2); compare(win.visiblePanes(), [2, 3])
        win.width = 600; compare(win.mode, 1); compare(win.visiblePanes(), [2])
        win.width = 1400; compare(win.mode, 3); compare(win.visiblePanes(), [1, 2, 3])
    }
}
```

`tests/qml/tst_articlelist.qml`:
```qml
import QtQuick
import QtTest
import Rill

TestCase {
    id: tc
    name: "ArticleList"
    when: windowShown
    width: 400; height: 600

    Component { id: comp; ArticleList { width: 360; height: 600 } }

    function init() { App.selectView(3, 0); tryCompare(App.articles, "count", 5) }   // All

    function test_seedIsVisibleNewestFirst() {
        const l = createTemporaryObject(comp, tc); verify(l)
        compare(App.articles.count, 5)
        compare(App.articleDetails(App.articles.articleIdAt(0)).title, "Alpha one")
        compare(App.articleDetails(App.articles.articleIdAt(1)).title, "Beta one")
    }
    function test_activateMarksReadAndEmits() {
        const l = createTemporaryObject(comp, tc); verify(l)
        const spy = createTemporaryQmlObject('import QtTest; SignalSpy { }', tc)
        spy.target = l; spy.signalName = "articleActivated"
        l.activate(1)
        compare(spy.count, 1)
        compare(l.currentArticleId, App.articles.articleIdAt(1))
        verify(App.articles.isReadAt(1))
        l.toggleRead(); verify(!App.articles.isReadAt(1))
        l.next(); compare(App.articles.rowForArticle(l.currentArticleId), 2)
        l.previous(); compare(App.articles.rowForArticle(l.currentArticleId), 1)
    }
    function test_nextUnreadSkipsReadRows() {
        const l = createTemporaryObject(comp, tc); verify(l)
        l.activate(0)                                   // row 0 read now
        l.nextUnread()
        const row = App.articles.rowForArticle(l.currentArticleId)
        verify(row > 0); verify(App.articles.isReadAt(row))   // activation marks it read
    }
    function test_clearHidesReadRows() {
        App.selectView(0, 0)                            // Unread: 4 rows (Alpha three is read)
        tryCompare(App.articles, "count", 4)
        const l = createTemporaryObject(comp, tc); verify(l)
        l.activate(0)                                   // sticky: still 4 rows after reading one
        compare(App.articles.count, 4)
        l.clearRead()
        tryCompare(App.articles, "count", 3)
        compare(l.currentArticleId, 0)
    }
    function test_starToggleRoundTrips() {
        const l = createTemporaryObject(comp, tc); verify(l)
        l.activate(2)
        l.toggleStar(); verify(App.articleDetails(l.currentArticleId).isStarred)
        l.toggleStar(); verify(!App.articleDetails(l.currentArticleId).isStarred)
    }
}
```
If an `activate()` in `test_clearHidesReadRows` leaves `currentArticleId` non-zero after `clearRead()` because the current row was itself cleared, the model's `rowForArticle` returns −1 and `clearRead()` in `ArticleList.qml` sets `list.currentIndex` to −1; then assert `compare(App.articles.rowForArticle(l.currentArticleId), -1)` instead of `compare(l.currentArticleId, 0)` — pick whichever the existing implementation does and keep the stronger assertion that the hidden row is gone.

- [ ] **Step 2: Build and confirm failure**

`cmake --build build && QT_FORCE_STDERR_LOGGING=1 ctest --test-dir build -R tst_qml --output-on-failure`. Expected: `Main` and `ArticleList` cannot be created — `App is not defined`.

- [ ] **Step 3: Replace the harness main**

`tests/qml/main.cpp`:
```cpp
#include <QtQuickTest/quicktest.h>
#include <QGuiApplication>
#include <QTemporaryDir>
#include <QDateTime>
#include <QtQml>
#include <QtQml/qqmlextensionplugin.h>
#include <QtWebEngineQuick/qtwebenginequickglobal.h>
#include "store/Store.h"
#include "sync/SyncEngine.h"
#include "theme/ThemeProvider.h"
#include "AppController.h"
#include "Settings.h"

Q_IMPORT_QML_PLUGIN(RillPlugin)

namespace {
rill::ParsedItem item(const QString& title, qint64 published) {
    rill::ParsedItem i;
    i.guid = "urn:" + title; i.url = "https://example.test/" + title; i.title = title; i.author = "Seed";
    i.summary = title + " summary"; i.contentHtml = "<p>" + title + "</p>";
    i.publishedAt = QDateTime::fromSecsSinceEpoch(published, Qt::UTC);
    return i;
}

void seed(rill::Store& store) {
    const qint64 local = store.accountByKind("local")->id;
    rill::FolderRecord tech; tech.accountId = local; tech.title = "Tech";
    const qint64 techId = store.upsertFolder(tech);
    rill::FeedRecord alpha; alpha.accountId = local; alpha.folderId = techId; alpha.url = "https://alpha.example/feed"; alpha.title = "Alpha";
    rill::FeedRecord beta; beta.accountId = local; beta.url = "https://beta.example/feed"; beta.title = "Beta";
    const qint64 alphaId = store.upsertFeed(alpha), betaId = store.upsertFeed(beta);
    store.upsertArticles(alphaId, {item("Alpha one", 1700000300), item("Alpha two", 1700000200), item("Alpha three", 1700000100)}, 1700000400);
    store.upsertArticles(betaId, {item("Beta one", 1700000250), item("Beta two", 1700000050)}, 1700000400);
    store.setRead(store.articleByRemoteId("urn:Alpha three").value_or(rill::ArticleRecord{}).id > 0
                      ? store.articleByRemoteId("urn:Alpha three")->id
                      : store.articles({rill::ViewKind::Feed, alphaId}).last().id, true);
}
}

int main(int argc, char** argv) {
    QtWebEngineQuick::initialize();
    QGuiApplication app(argc, argv);
    QGuiApplication::setApplicationName("rill-qml-tests");

    rill::Store store;
    if (!store.open(":memory:")) return 2;
    QTemporaryDir tmp;
    Settings settings(tmp.filePath("settings.ini"));
    rill::ThemeProvider theme(QStringLiteral("/nonexistent-rill-theme-dir"));
    theme.setFontResolver([](const QString&) { return QStringLiteral("monospace"); });
    rill::SyncEngine engine(store);                 // no source factory: refresh is a no-op
    AppController controller(store, engine, settings, theme, nullptr);
    controller.ensureDefaultAccounts();
    seed(store);

    qmlRegisterSingletonInstance("Rill", 1, 0, "Theme", &theme);
    qmlRegisterSingletonInstance("Rill", 1, 0, "App", &controller);
    return quick_test_main(argc, argv, "rillqml", QUICK_TEST_SOURCE_DIR);
}
```
Local feeds store `guid` in `ArticleRecord::guid`, not `remoteId`, so `articleByRemoteId("urn:Alpha three")` returns nothing for local rows; simplify the read-marking line to `store.setRead(store.articles({rill::ViewKind::Feed, alphaId}).last().id, true)` (the Feed view orders newest first, so the last row is "Alpha three") — the plan shows both so the implementer knows why the simpler form is right.

`tests/qml/CMakeLists.txt`:
```cmake
qt_add_executable(tst_qml main.cpp)
target_link_libraries(tst_qml PRIVATE rillqmlplugin rillapp rillreader rilltheme rillcore Qt6::QuickTest Qt6::Qml Qt6::Quick Qt6::WebEngineQuick)
target_include_directories(tst_qml PRIVATE ${CMAKE_SOURCE_DIR}/src/app ${CMAKE_SOURCE_DIR}/src/core)
target_compile_definitions(tst_qml PRIVATE QUICK_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME tst_qml COMMAND tst_qml -platform offscreen)
set_tests_properties(tst_qml PROPERTIES LABELS "qml;webengine" ENVIRONMENT "QTWEBENGINE_CHROMIUM_FLAGS=--no-sandbox --disable-gpu")
```
Keep whatever label the existing file already sets and add `webengine` (the `ArticleView` inside `Main` instantiates a `WebEngineView`). `quick_test_main` reuses the `QGuiApplication` that already exists; `QtWebEngineQuick::initialize()` must precede its construction.

- [ ] **Step 4: Run**

`cmake --build build && QT_FORCE_STDERR_LOGGING=1 ctest --test-dir build -R tst_qml --output-on-failure`. Expected: every existing QML suite (style, badge, articlerow, splitter, toast, toggle) still passes, plus `Main` (7 functions) and `ArticleList` (5 functions). A `Main` instantiation error is a real defect in the harness, not a reason to skip the test: read the stderr line it prints.

- [ ] **Step 5: Commit**

`git add -A && git commit -m "test(qml): Quick Test harness over a real App; Main layout and ArticleList tests"`

---

### Task 6: Packaging — desktop entry, icons, AppStream metadata, install rules, PKGBUILD, check script

**Files:**
- Create: `data/rill.desktop`, `data/rill.svg`, `data/org.rill.Rill.metainfo.xml`, `data/icons/CMakeLists.txt` (generated PNG rule), `PKGBUILD`, `scripts/check.sh`
- Modify: `CMakeLists.txt`, `src/app/CMakeLists.txt`, `.gitignore`

**Interfaces:**
- Consumes: `QGuiApplication::setDesktopFileName("rill")` in `main.cpp` (the `.desktop` basename must be `rill`), `rill --add <url>` and `--import <file>` command-line options.
- Produces: `cmake --install build --prefix /usr` lays out `bin/rill`, `share/applications/rill.desktop`, `share/icons/hicolor/scalable/apps/rill.svg`, `share/icons/hicolor/{16x16,32x32,48x48,64x64,128x128,256x256,512x512}/apps/rill.png`, `share/metainfo/org.rill.Rill.metainfo.xml`; `makepkg -f` in the repo root produces `rill-0.1.0-1-x86_64.pkg.tar.zst`; `scripts/check.sh` runs the validators.

- [ ] **Step 1: Desktop entry, icon, metainfo**

`data/rill.desktop`:
```ini
[Desktop Entry]
Type=Application
Name=Rill
GenericName=RSS Reader
Comment=Keyboard-first RSS reader with FreshRSS sync
Exec=rill %u
TryExec=rill
Icon=rill
Terminal=false
Categories=Network;Feed;Qt;
MimeType=text/x-opml+xml;x-scheme-handler/feed;
Keywords=rss;atom;feed;reader;freshrss;
StartupWMClass=rill
StartupNotify=true
```
`%u` hands a single URL/file to Rill; `main.cpp` must accept a positional argument: if it ends with `.opml` (case-insensitive) treat it as `--import`, otherwise treat it as `--add` — add that branch in `main.cpp` next to the existing option handling (`parser.positionalArguments()`), and a `feed:` scheme prefix is stripped to `https://` before `--add`.

`data/rill.svg` — a 512×512 icon in Omarchy's flat style: a square with a 1-px stroke and three concentric quarter-circle arcs (the RSS mark) in the top-left, plus a dot; sharp corners; foreground `#c9d1d9` on background `#1b1f24`, arcs `#7fb4ca`:
```xml
<svg xmlns="http://www.w3.org/2000/svg" width="512" height="512" viewBox="0 0 512 512">
  <rect x="8" y="8" width="496" height="496" fill="#1b1f24" stroke="#c9d1d9" stroke-width="16"/>
  <g fill="none" stroke="#7fb4ca" stroke-width="40" stroke-linecap="square">
    <path d="M136 376 A 240 240 0 0 0 376 136" opacity="0.55"/>
    <path d="M136 296 A 160 160 0 0 0 296 136" opacity="0.8"/>
    <path d="M136 216 A 80 80 0 0 0 216 136"/>
  </g>
  <rect x="120" y="360" width="56" height="56" fill="#c9d1d9"/>
</svg>
```
(Adjust the arc geometry until the three arcs sit in the top-right quadrant of the square with the dot in the bottom-left; the plan's aim is a recognisable, flat RSS mark, not these exact coordinates.)

`data/org.rill.Rill.metainfo.xml`:
```xml
<?xml version="1.0" encoding="UTF-8"?>
<component type="desktop-application">
  <id>org.rill.Rill</id>
  <name>Rill</name>
  <summary>Keyboard-first RSS reader for Omarchy</summary>
  <metadata_license>CC0-1.0</metadata_license>
  <project_license>MIT</project_license>
  <description>
    <p>Rill is a fast, keyboard-driven RSS reader in the spirit of Reeder Classic. It reads local feeds, imports OPML, syncs with FreshRSS and keeps a Read Later list, with a Reader View and full-text search.</p>
  </description>
  <launchable type="desktop-id">rill.desktop</launchable>
  <provides><binary>rill</binary></provides>
  <url type="homepage">https://github.com/zainou/rill</url>
  <content_rating type="oars-1.1"/>
  <releases>
    <release version="0.1.0" date="2026-09-05"/>
  </releases>
</component>
```
Add a `LICENSE` file with the MIT text and the copyright line `Copyright (c) 2026 Peter Baricic` if the repo has none (check `ls LICENSE*` first).

- [ ] **Step 2: Install rules and icon generation**

Append to `src/app/CMakeLists.txt`:
```cmake
include(GNUInstallDirs)
install(TARGETS rill RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
```
Create `data/icons/CMakeLists.txt` and `add_subdirectory(data/icons)` from the root `CMakeLists.txt` after `add_subdirectory(src/app)`:
```cmake
include(GNUInstallDirs)
find_program(RSVG_CONVERT rsvg-convert)
set(RILL_ICON_SVG ${CMAKE_SOURCE_DIR}/data/rill.svg)
install(FILES ${RILL_ICON_SVG} DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES ${CMAKE_SOURCE_DIR}/data/rill.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES ${CMAKE_SOURCE_DIR}/data/org.rill.Rill.metainfo.xml DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)
if(RSVG_CONVERT)
    set(_pngs)
    foreach(size 16 32 48 64 128 256 512)
        set(_png ${CMAKE_CURRENT_BINARY_DIR}/${size}/rill.png)
        add_custom_command(OUTPUT ${_png}
            COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/${size}
            COMMAND ${RSVG_CONVERT} -w ${size} -h ${size} -o ${_png} ${RILL_ICON_SVG}
            DEPENDS ${RILL_ICON_SVG} VERBATIM)
        list(APPEND _pngs ${_png})
        install(FILES ${_png} DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/${size}x${size}/apps)
    endforeach()
    add_custom_target(rill_icons ALL DEPENDS ${_pngs})
else()
    message(WARNING "rsvg-convert not found: only the scalable icon will be installed")
endif()
```

- [ ] **Step 3: PKGBUILD and check script**

`PKGBUILD` (builds from the checked-out tree, so `makepkg -f` works without a tarball):
```bash
# Maintainer: Peter Baricic <hi@zainou.com>
pkgname=rill
pkgver=0.1.0
pkgrel=1
pkgdesc="Keyboard-first RSS reader for Omarchy with FreshRSS sync"
arch=('x86_64')
url="https://github.com/zainou/rill"
license=('MIT')
depends=('qt6-base' 'qt6-declarative' 'qt6-webengine' 'qt6-svg' 'hicolor-icon-theme')
makedepends=('cmake' 'ninja' 'librsvg')
options=('!debug')

build() {
    cmake -S "$startdir" -B "$srcdir/build" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr -DRILL_BUILD_TESTS=OFF
    cmake --build "$srcdir/build"
}

package() {
    DESTDIR="$pkgdir" cmake --install "$srcdir/build"
    install -Dm644 "$startdir/LICENSE" "$pkgdir/usr/share/licenses/$pkgname/LICENSE"
}
```
Add a `RILL_BUILD_TESTS` option to the root `CMakeLists.txt` (`option(RILL_BUILD_TESTS "Build tests" ON)`; wrap `enable_testing()` and `add_subdirectory(tests)` in `if(RILL_BUILD_TESTS)`), and drop `QuickTest Test` from the `find_package` components when it is OFF (split the component list: always-required first, then `if(RILL_BUILD_TESTS) find_package(Qt6 REQUIRED COMPONENTS QuickTest Test) endif()`).

`scripts/check.sh` (executable):
```bash
#!/usr/bin/env bash
# Validates packaging metadata and runs the test suite. Usage: scripts/check.sh [build-dir]
set -euo pipefail
cd "$(dirname "$0")/.."
build=${1:-build}
desktop-file-validate data/rill.desktop
appstreamcli validate --no-net data/org.rill.Rill.metainfo.xml
xmllint --noout data/rill.svg 2>/dev/null || true
cmake -S . -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Debug >/dev/null
cmake --build "$build"
QT_FORCE_STDERR_LOGGING=1 ctest --test-dir "$build" --output-on-failure
echo "check: ok"
```
`.gitignore` additions: `pkg/`, `src/rill-*/` is not needed (we build from `$startdir`), but add `*.pkg.tar.zst`, `pkg/`, `src/build/` — wait: `$srcdir` is `<repo>/src`, so the build lands in `src/build/`; ignore exactly `src/build/` and `pkg/` and `*.pkg.tar.zst`.

- [ ] **Step 4: Validate**

```bash
desktop-file-validate data/rill.desktop
appstreamcli validate --no-net data/org.rill.Rill.metainfo.xml
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug && cmake --build build
DESTDIR=$S/stage cmake --install build --prefix /usr && find $S/stage -type f | sort
makepkg -f --noconfirm 2>&1 | tail -5 && ls *.pkg.tar.zst && pacman -Qlp rill-0.1.0-1-x86_64.pkg.tar.zst
QT_FORCE_STDERR_LOGGING=1 ctest --test-dir build --output-on-failure
```
Expected: both validators print no errors (AppStream `validate` may print `info`/`pedantic` hints; those are fine, `warning`/`error` are not); the staged tree lists exactly the files from the Interfaces block plus `LICENSE` is not staged (the PKGBUILD installs it); the package lists `usr/bin/rill`, the desktop file, eight icons, the metainfo and the licence. Do **not** run `pacman -U` — installing is the user's call. Remove the `src/build/` and `pkg/` directories and the package file after the check so the tree is clean apart from ignored paths.

- [ ] **Step 5: Commit**

`git add -A && git commit -m "build: desktop entry, icons, AppStream metadata, install rules, PKGBUILD and check script"`

---

### Task 7: Documentation, motion checklist keyboard pass, plan amendments

**Files:**
- Modify: `README.md`, `docs/MOTION-CHECKLIST.md`, `docs/superpowers/specs/2026-09-04-rill-design.md`, `docs/superpowers/plans/2026-09-05-rill-freshrss.md`

- [ ] **Step 1: README**

Replace the "Build"/"Run" sections' lead-in with an "Install" section placed before "Build":
````markdown
## Install (Arch / Omarchy)

```bash
git clone https://github.com/zainou/rill && cd rill
makepkg -si
```

This builds a Release binary and installs `rill`, its desktop entry, icons and AppStream
metadata under `/usr`. Launch it from the Omarchy menu (Super+Space → Rill) or run `rill`.
`rill <file.opml>` imports subscriptions; `rill <url>` saves a page to Read Later.

## FreshRSS

Open Settings (`Ctrl+,`) → Accounts → "Add account…" under FreshRSS. Rill uses the Google
Reader compatible API: enable it in FreshRSS under Settings → Authentication and set an API
password. Rill stores only the auth token it receives at sign-in, never the password. When a
token stops working, a banner offers "Sign in again"; queued read/star changes are pushed on
the next successful sync.
````
Also correct the Build section's dependency list to name the Arch packages (`qt6-base qt6-declarative qt6-webengine qt6-svg cmake ninja librsvg`) and mention `scripts/check.sh`.

- [ ] **Step 2: Motion checklist keyboard and search pass**

Append rows 19–24 to `docs/MOTION-CHECKLIST.md`:
```markdown
| 19 | ←/→ across all four panes with Accounts shown (U) | focus inset moves without any pane sliding in 3-pane mode; sidebar slides in/out in 2-pane mode | [ ] |
| 20 | Search (`/`), type, Esc | field slides open over 180 ms, results replace the list with a cross-fade, Esc restores the view | [ ] |
| 21 | FreshRSS sign-in banner | slides down under the top edge over 220 ms; dismiss slides it back | [ ] |
| 22 | Add FreshRSS account (Settings) | dialog scales/fades in over 200 ms; "Signing in…" state disables the button | [ ] |
| 23 | Sync with pending actions (R) | status line shows pending count falling to 0; no list jump when remote state arrives | [ ] |
| 24 | Re-login after an auth error | banner disappears, sync resumes, queued changes reach the server | [ ] |
```

- [ ] **Step 3: Spec and plan amendments**

In the spec append to §7 (FreshRSS) a short "Implementation notes" paragraph: first sync = unread ∪ starred ∪ last 30 days, incremental window = last sync − 5 min with up to 10 pages of 500, remote state applied after every item fetch, mark-all-read maps `feed:`/`folder:`/`all` scopes to GReader streams, poisoned actions dropped after 10 attempts, `auth:` errors stop the drain and raise the banner. Add to this plan a `## Post-execution amendments (2026-09-05)` section listing anything the execution changed against the text above (rulings), and carry-overs still open (per-account change signal, the fired-QTimer leak in the extractor's timeout path if still present, keyboard-shortcut discoverability).

- [ ] **Step 4: Commit**

`git add -A && git commit -m "docs: install and FreshRSS guides, motion checklist keyboard pass, plan amendments"`

---

## Self-review notes

- **Spec coverage.** §7 (FreshRSS via GReader API, token only) → Tasks 2–4. §8 (queue drain before fetch, opposite-action coalescing, poison cap, auth stop) → Task 1 + Task 3 tests. §6 (state reconciliation after items) → Task 1 engine change, Task 3 `fetchStateIds`. §17 (non-modal "Sign in again" banner, Settings account management) → Task 4. §19 (desktop entry, icons, metainfo, PKGBUILD) → Task 6. Plan 2 carry-overs: Quick Test harness with a real `App` → Task 5; `setAccountSyncResult` → Task 1; per-account change signal stays parked (Task 7 lists it).
- **Type consistency.** `FreshRssClient` method names used by `FreshRssSource` (`subscriptionList`, `streamItemIds(stream, excludeTag, n, cb)`, `streamContents(stream, olderThan, n, continuation, cb)`, `itemContents(ids, cb)`, `editTag(ids, add, remove, cb)`, `markAllAsRead(stream, cutoffSecs, cb)`, `login(email, password, cb)`) match Task 2's header. `GReaderItem` fields (`id`, `title`, `url`, `author`, `contentHtml`, `published`, `categories`, `feedStreamId`) and `GReaderSubscription` (`id`, `title`, `url`, `htmlUrl`, `categories` as `QList<QPair<QString,QString>>`) match. `Store::setAccountAuthToken/setAccountSyncResult` (Task 1) are what Task 4 calls. `FakeGReaderServer` members used in Tasks 3–4 (`items`, `subscriptions`, `validToken`, `editCalls`, `markAllCalls`, `requests()`, `baseUrl()`, `Item{longId,title,url,author,content,feedStreamId,published,read,starred}`, `Subscription{id,title,url,htmlUrl,categories}`) are defined in Task 2 — implementers of Task 2 must keep those names.
- **Ordering.** Task 4 depends on Tasks 1–3; Task 5 depends on Task 4 only for the extra controller members it does not exercise (safe to run after 4); Task 6 is independent of 1–5 except for the positional-argument change in `main.cpp`, which touches the same file as Task 4's factory change — sequential execution avoids the conflict.
- **Environment.** Every offscreen run uses the Global Constraints env; Task 6's `makepkg -f` is the only step that builds a Release binary and takes several minutes; no step launches the GUI on the live desktop.

## Post-execution amendments (2026-09-05)

### Rulings applied during execution

- **Task 1:** `ActionQueue::DrainResult` gained a `stoppedOn` field; `SyncEngine::runAccount` now finishes the account with any `auth:` error returned by the drain and skips the fetch step when the drain terminates early. New test `authFailureInDrainFinishesAccountWithoutFetching` covers this path.
- **Task 2:** The plan's `itemContents` batching leaked through self-referencing `shared_ptr<std::function>`; replaced with a recursive private member `itemContentsStep` that reuses the existing `post()` infrastructure. JSON response validation is now strict: `parseJson` checks for `QJsonParseError` and the expected array key; parse failures resolve with `bad response: <error>`. The unused, non-compiling `wait<T>` test helper was removed. `FakeGReaderServer` now sorts items newest-first by default, honours the `n` limit parameter, treats `ot` (olderThan) inclusively, returns a decimal `continuation` token, accepts the `c=` parameter for pagination, and gained an override switch (`overridePath`, `overrideStatus`, `overrideBody`) for error injection. Added tests: `malformedJsonIsAnError`, `serverErrorIsHttpError`, `streamContentsPagesWithContinuation`.
- **Task 3:** `mark_all_read` scopes are now validated strictly: only `feed:<id>`, `folder:<id>`, and `all` are accepted; unknown scopes fail without calling the server. The unread/starred union now uses a `QSet` for deduplication. Added tests: `unknownScopeFailsWithoutCallingServer`, `allScopeMapsToReadingList`.
- **Task 4:** `TextField.qml` gained an `echoMode` property; the FreshRSS password field masks input and clears itself on dialog close or successful sign-in. `ConfirmDialog.pendingRemove` is reset before the mark-all-read dialog reuses the same component. Two plan one-liners with `;` after grouped-property blocks were reformatted for readability.
- **Task 5:** `ArticleListModel` gained a `count` Q_PROPERTY to support `App.articles.count` from QML test code. The QML test harness registers a test-only `TestSeed` singleton with `resetArticles`, `addFeedWithUnread`, and `removeFeed` methods, since QtQuickTest runs functions alphabetically over one shared data store; every test file's `init()` resets the view and rows. `Main.qml` gained a `property alias confirmDialog: confirm` for test access. The plan's `test_stackModePushesAndPops` expected `popStack()` to return true at the stack floor, but the code (and spec) returns false since popping at the floor is a no-op; the test assertion was corrected. Added test `test_confirmPendingRemoveResetBeforeMarkAllRead`.
- **Task 6:** Launch argument normalization moved to a `classifyLaunchArgument` function in `src/app/LaunchArgument.h`, which converts local-file URIs via `QUrl::toLocalFile`, treats `.opml` as imports, and converts `feed:` and `feed://` URLs to `https://`; tested by `tst_launchargument`. The desktop file's `Categories` field is `Network;Feed;` (without `Qt`). `.gitignore` gained `pkg/`, `src/build/`, and `*.pkg.tar.zst` entries. A `LICENSE` file with MIT terms was added. The AppStream metainfo includes a `<developer>` element with project attribution.

- **Final review fix wave:** the auth banner was pinned visible by an `anchors.top` + `y` binding conflict (now driven by `y` like the toast, with a `Main.banner` alias and a QML test); auth failures no longer bump action attempts and `SyncEngine::refreshAll` skips accounts whose last error is `auth:` unless forced; `Store::applyRemoteState` leaves articles with pending actions alone and skips the read pass while a `mark_all_read` is pending; `reloginAccount` tolerates an account removed mid-login; the sync chain finishes quietly when its account is removed mid-run; the database file and its WAL/SHM are set owner-only (spec §16); `rill <file.opml>` forwards `import <path>` to a running instance; `FreshRssClient::setEndpoint` adds `https://` when no scheme is given and strips a trailing `/api/greader.php`; new tests cover each of these plus server-side unsubscription. The re-review of that wave found two residuals, fixed inline: forwarded launch arguments containing line breaks are rejected (the instance protocol is line-based), and endpoint normalisation detects a scheme by `://` because `QUrl::scheme()` misreads `host:port`.

### Carried over

- `SyncEngine`: a failed `fetchStateIds` is not logged; silent skips are used to tolerate incremental sync hiccups.
- `Store.cpp` (~774 lines) and `AppController.cpp` (~450 lines) are candidates for module splits to reduce complexity.
- No `applyRemoteState` test covers empty id sets or a second account's rows; isolation is currently by SQL join.
- `FakeGReaderServer` override switch leaves `overrideBody` stale after a triggered override; a follow-up pass can clean that up.
- `ArticleList.qml` remove transition logs `PauseAnimation: Cannot set a duration of < 0` under fast test timing when stagger values go negative.
- Per-account change signal (from Plan 2) remains unimplemented; the fired-QTimer leak in the extractor's timeout path (Plan 2) is unverified.
- Pre-existing CMake warning about the `rillqml` module's OUTPUT_DIRECTORY setting.
- `tst_qml` test runs print WebEngine offscreen noise: Vulkan/GPUInfo diagnostics, `WebEngineProfilePrototype` deprecation warnings, and `rill-reader.js` qrc missing in the test binary.

### Final review minors (carried over, 2026-09-05)

- `addFreshRssAccount`: an endpoint without a scheme should get `https://` prepended at the controller level too (the client now normalises); consider warning for plain `http://`.
- `FreshRssDialog.qml`: `error.text` is not cleared in `onOpened`, so a stale failure shows on the next open.
- `addFreshRssAccount`/`reloginAccount` call `refreshAll(true)`, a no-op while a sync runs; queue a follow-up on `SyncEngine::finished`.
- `streamItemIds(…, 10000)`: more than 10 000 unread on the server truncates the id list and the overflow is marked read locally; page the `ids` endpoint with `c` (spec §7 sets `n=10000`, so this is a spec issue too).
- `FreshRssClient`/`FreshRssSource` never log; the `rill.freshrss` category (§17) is unused.
- `classify()` puts up to 120 bytes of body into the error string shown in toasts; take the first line only.
- `LaunchArgument`: `https://host/feeds.opml` is classified as an import and fails; treat only local paths as imports.
- `AccountsModel` could expose `needsLogin` as a role instead of per-row `Connections` in Settings.
- `tests/qml/main.cpp`: `static TestSeed` holds a reference to a stack-local `Store`; make it a plain local.
- `Dialog.qml` card uses `anchors.centerIn` + `y` (pre-existing no-op pattern like the banner bug).
- `FakeGReaderServer` filters `stream/contents` by `published >= ot`, real FreshRSS filters by entry id; document.
- PKGBUILD has no `source=()`/`pkgver()` (local build only); spec §19's LTO (`CMAKE_INTERPROCEDURAL_OPTIMIZATION`) is not set; README still lists `QuickTest, Test` as required.
- Dropped poisoned actions are only logged; §17 suggests a toast.
