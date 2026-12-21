#include "../AccountFixture.h"
#include <QtTest>
#include <QSqlQuery>
#include "store/Store.h"
#include "sync/ActionQueue.h"
#include "FakeSource.h"

using namespace rill;

class tst_actionqueue : public QObject {
    Q_OBJECT
    qint64 acc = 0, art1 = 0, art2 = 0;
    void seed(Store& s) {
        AccountRecord a; a.kind = "local"; a.name = "L"; acc = s.addAccount(a);
        FeedRecord f; f.accountId = acc; f.url = "https://x/feed"; f.title = "X"; const qint64 feed = s.upsertFeed(f);
        ParsedItem i1; i1.guid = "1"; i1.title = "1"; ParsedItem i2; i2.guid = "2"; i2.title = "2";
        s.upsertArticles(feed, {i1, i2}, 100);
        const auto rows = s.articles({ViewKind::All});
        art1 = rows[0].id; art2 = rows[1].id;
    }
private slots:
    void unsupportedActionsWaitForCapabilityWithoutLosingOrder() {
        Store store; QVERIFY(store.open(":memory:")); seed(store);
        ActionQueue q(store);
        q.recordMarkAllRead(acc, "all", 2, 2);
        q.record(acc, art1, "unread", 3);
        q.record(acc, art2, "star", 4);
        FakeSource src;
        src.caps.markAllRead = false;
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("^Deferring unsupported edits for account [0-9]+$"));
        q.drain(src, acc, [](auto result) { QCOMPARE(result.pushed, 1); });
        QCOMPARE(src.pushed.first().action, "star");
        QCOMPARE(store.pendingActions(acc).size(), 2);
        src.caps.markAllRead = true;
        q.drain(src, acc, [](auto result) { QCOMPARE(result.pushed, 2); });
        QCOMPARE(src.pushed.at(1).action, "mark_all_read");
        QCOMPARE(src.pushed.last().action, "unread");
        QVERIFY(store.pendingActions(acc).isEmpty());
    }
    void markAllReadSeparatesIndividualEdits() {
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        ActionQueue q(s);
        q.record(acc, art1, "read", 1);
        q.recordMarkAllRead(acc, "all", 2, 2);
        q.record(acc, art1, "unread", 3);
        QCOMPARE(s.pendingActions(acc).last().action, "unread");
    }
    void undoCancelledStreamKeepsEarlierAndLaterIntent() {
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        ActionQueue q(s);
        q.record(acc, art1, "unread", 1);
        const auto stream = q.recordMarkAllRead(acc, "all", 2, 2);
        q.record(acc, art1, "unread", 2);
        q.record(acc, art2, "unread", 2);
        q.record(acc, art2, "read", 2);
        QVERIFY(q.undoReads(acc, {.restored = {}, .keptRead = {art2}, .keptUnread = {art1}}, stream, 2));
        QCOMPARE(s.pendingActionsFor(acc, art1).size(), 1);
        q.record(acc, art1, "read", 3);
        const auto pending = s.pendingActions(acc);
        QCOMPARE(pending.size(), 1);
        QCOMPARE(pending.first().articleId, art2);
        QCOMPARE(pending.first().action, "read");
    }
    void undoUnacknowledgedStreamOrdersCorrections() {
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        ActionQueue q(s);
        const auto stream = q.recordMarkAllRead(acc, "all", 2, 2);
        FakeSource src;
        src.failActions.insert("mark_all_read");
        src.failureMessage = "network: lost response";
        q.drain(src, acc, [](auto r) { QCOMPARE(r.failed, 1); });
        src.failureMessage = "http 400: rejected";
        q.drain(src, acc, [](auto r) { QCOMPARE(r.failed, 1); });
        QVERIFY(s.pendingAction(stream)->deliveryStarted);
        QVERIFY(q.undoReads(acc, {.restored = {art1, art2}, .keptRead = {}, .keptUnread = {}}, stream, 3));
        q.record(acc, art2, "read", 4);
        src.failActions.clear();
        q.drain(src, acc, [](auto r) { QCOMPARE(r.pushed, 2); });
        QCOMPARE(src.pushed.first().action, "mark_all_read");
        QCOMPARE(src.pushed.last().action, "unread");
        QCOMPARE(src.pushed.last().articleId, art1);
        QVERIFY(s.pendingActions(acc).isEmpty());
    }
    void oppositeNames() {
        QCOMPARE(ActionQueue::opposite("read"), "unread");
        QCOMPARE(ActionQueue::opposite("unread"), "read");
        QCOMPARE(ActionQueue::opposite("star"), "unstar");
        QCOMPARE(ActionQueue::opposite("unstar"), "star");
        QCOMPARE(ActionQueue::opposite("mark_all_read"), "");
    }
    void coalescesOpposites() {
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        ActionQueue q(s);
        q.record(acc, art1, "read", 1);
        QCOMPARE(s.pendingActionCount(), 1);
        q.record(acc, art1, "unread", 2);
        QCOMPARE(s.pendingActionCount(), 0);                  // read then unread → nothing
        q.record(acc, art1, "star", 3);
        q.record(acc, art1, "star", 4);
        QCOMPARE(s.pendingActionCount(), 1);                  // duplicate ignored
        q.record(acc, art2, "read", 5);
        QCOMPARE(s.pendingActionCount(), 2);                  // different article kept
    }
    void readBatchRespectsPendingEditsAndAccountBoundaries() {
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        ActionQueue q(s);
        q.record(acc, art1, "unread", 1);
        q.record(acc, art2, "star", 2);
        QVERIFY(q.recordReads(acc, {art1, art2}, 3));
        QVERIFY(s.pendingActionsFor(acc, art1).isEmpty());
        auto actions = s.pendingActionsFor(acc, art2);
        QCOMPARE(actions.size(), 2);
        QCOMPARE(actions.last().action, "read");
        q.recordMarkAllRead(acc, "all", 4, 4);
        QVERIFY(q.recordReads(acc, {art2}, 5));
        QCOMPARE(s.pendingActionsFor(acc, art2).size(), 3);
        q.record(acc, art1, "unread", 6);
        AccountRecord other; other.kind = "local"; other.name = "Other";
        FeedRecord f; f.accountId = rill::AccountFixture::insert(s, other); f.url = "https://other/feed";
        ArticleRecord a; a.feedId = s.upsertFeed(f); a.guid = "other"; a.title = "other";
        const auto foreign = s.insertRemoteArticle(a);
        QVERIFY(foreign > 0);
        QVERIFY(!q.recordReads(acc, {art1, foreign}, 7));
        QCOMPARE(s.pendingActionsFor(acc, art1).size(), 1);  // cancellation also rolls back
        QVERIFY(s.pendingActionsFor(acc, foreign).isEmpty());
    }
    void claimPrecedesDispatchAndSurvivesInterruption() {
        QTemporaryDir tmp;
        const auto path = tmp.filePath("claim.db");
        const auto cleanup = qScopeGuard([] { QSqlDatabase::removeDatabase("claim-test"); });
        auto db = QSqlDatabase::addDatabase("QSQLITE", "claim-test");
        db.setDatabaseName(path);
        {
            Store s; QVERIFY(s.open(path)); seed(s);
            ActionQueue queue(s);
            queue.record(acc, art1, "read", 1);
            queue.record(acc, art2, "star", 2);
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(q.exec("CREATE TRIGGER stop_claim BEFORE UPDATE ON pending_actions BEGIN SELECT RAISE(ABORT,'stop'); END"));
            FakeSource source;
            queue.drain(source, acc, [](auto r) { QVERIFY(!r.stoppedOn.isEmpty()); });
            QVERIFY(source.pushed.isEmpty());
            QVERIFY(q.exec("DROP TRIGGER stop_claim"));
            const auto rows = s.pendingActions(acc);
            QCOMPARE(rows.size(), 2);
            QVERIFY(!s.claimActions(acc, {rows.first().id, rows.last().id + 1}));
            QVERIFY(!s.pendingAction(rows.first().id)->deliveryStarted);
            QVERIFY(!s.claimActions(acc + 1, {rows.first().id}));
            QVERIFY(!s.pendingAction(rows.first().id)->deliveryStarted);
            struct Interrupted : FakeSource {
                void pushAction(const PendingAction& a, const std::optional<ArticleRecord>&, Callback<Unit>) override {
                    pushed << a; // terminate before acknowledgement
                }
            } interrupted;
            queue.drain(interrupted, acc, [](auto) { QFAIL("unexpected reply"); });
            QCOMPARE(interrupted.pushed.size(), 1);
            QVERIFY(q.exec("SELECT delivery_started, attempts FROM pending_actions ORDER BY id"));
            QVERIFY(q.next()); QCOMPARE(q.value(0).toInt(), 1); QCOMPARE(q.value(1).toInt(), 0);
            QVERIFY(q.next()); QCOMPARE(q.value(0).toInt(), 0);
        }
        Store reopened; QVERIFY(reopened.open(path));
        ActionQueue queue(reopened);
        queue.record(acc, art1, "unread", 3);
        queue.record(acc, art2, "unstar", 3);
        FakeSource src;
        queue.drain(src, acc, [](auto r) { QCOMPARE(r.pushed, 2); });
        QCOMPARE(src.pushed.first().action, "read");
        QCOMPARE(src.pushed.last().action, "unread");
        QCOMPARE(reopened.pendingActionCount(), 0);
    }
    void reversalAfterUnacknowledgedPush_data() {
        QTest::addColumn<bool>("restart");
        QTest::addColumn<bool>("failDelete");
        QTest::newRow("lost-reply") << false << false;
        QTest::newRow("lost-reply-reopen") << true << false;
        QTest::newRow("failed-local-delete") << false << true;
    }
    void reversalAfterUnacknowledgedPush() {
        QFETCH(bool, restart);
        QFETCH(bool, failDelete);
        QTemporaryDir dir;
        const auto path = dir.filePath("retry.db");
        auto store = std::make_unique<Store>();
        QVERIFY(store->open(path));
        seed(*store);
        const auto feed = store->article(art1)->feedId;
        QList<qint64> ids;
        for (const auto& name : {"first", "second"}) {
            ArticleRecord item; item.feedId = feed; item.title = item.guid = item.remoteId = name;
            ids << store->insertRemoteArticle(item);
        }
        struct Server : FakeSource {
            QSet<QString> unread{"first", "second"};
            bool loseReply = false;
            int readBatchSize() const override { return 100; }
            void finish(Callback<Unit> done) {
                if (std::exchange(loseReply, false)) done(Result<Unit>::failure("network: lost reply"));
                else done(Result<Unit>::success({}));
            }
            void pushReadBatch(const QStringList& remote, Callback<Unit> done) override {
                for (const auto& id : remote) unread.remove(id);
                finish(done);
            }
            void pushAction(const PendingAction& action, const std::optional<ArticleRecord>& item, Callback<Unit> done) override {
                if (action.action == "unread") unread.insert(item->remoteId);
                else unread.remove(item->remoteId);
                finish(done);
            }
        } server;
        auto queue = std::make_unique<ActionQueue>(*store);
        QCOMPARE(store->markReadByIds(ids).changed, 2);
        QVERIFY(queue->recordReads(acc, ids, 1));
        server.loseReply = !failDelete;
        ActionQueue::DrainResult result;
        const auto drain = [&] { queue->drain(server, acc, [&](auto r) { result = r; }); };
        if (failDelete) {
            {
                auto db = QSqlDatabase::addDatabase("QSQLITE", "failed-delete");
                db.setDatabaseName(path);
                QVERIFY(db.open());
                QSqlQuery q(db);
                QVERIFY(q.exec("CREATE TRIGGER reject_delete BEFORE DELETE ON pending_actions "
                               "BEGIN SELECT RAISE(ABORT,'stop'); END"));
                drain();
                QVERIFY(q.exec("DROP TRIGGER reject_delete"));
            }
            QSqlDatabase::removeDatabase("failed-delete");
        } else drain();
        QVERIFY(!result.stoppedOn.isEmpty());
        QVERIFY(server.unread.isEmpty());
        QCOMPARE(store->pendingActionCount(), 2);
        if (restart) {
            queue.reset();
            store = std::make_unique<Store>();
            QVERIFY(store->open(path));
            queue = std::make_unique<ActionQueue>(*store);
        }
        store->setRead(ids.first(), false);
        queue->record(acc, ids.first(), "unread", 2);
        drain();
        store->applyRemoteState(acc, server.unread, {});
        QVERIFY(!store->article(ids.first())->isRead);
        QVERIFY(store->article(ids.last())->isRead);
        QCOMPARE(store->pendingActionCount(), 0);

        // A subsequent bulk read must also compensate for a lost individual unread.
        store->setRead(ids.last(), false);
        queue->record(acc, ids.last(), "unread", 3);
        server.loseReply = true;
        drain();
        QCOMPARE(server.unread.size(), 2);
        QCOMPARE(store->markReadByIds(ids).changed, 2);
        QVERIFY(queue->recordReads(acc, ids, 4));
        drain();
        QVERIFY(server.unread.isEmpty());
        QCOMPARE(store->pendingActionCount(), 0);
    }
    void rejectedEditKeepsStreamOrder_data() {
        QTest::addColumn<bool>("streamFirst");
        QTest::newRow("stream-then-unread") << true;
        QTest::newRow("unread-then-stream") << false;
    }
    void rejectedEditKeepsStreamOrder() {
        QFETCH(bool, streamFirst);
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        ActionQueue queue(s);
        const auto scope = "feed:" + QString::number(s.article(art1)->feedId);
        if (streamFirst) QVERIFY(queue.recordMarkAllRead(acc, scope, 100, 100));
        queue.record(acc, art1, "unread", 100);
        if (!streamFirst) QVERIFY(queue.recordMarkAllRead(acc, scope, 100, 100));
        queue.record(acc, art2, "star", 100);
        FakeSource src;
        const auto actions = s.pendingActions(acc);
        src.failActions.insert(actions.first().action);
        queue.drain(src, acc, [](auto) {});
        QCOMPARE(src.pushed.size(), 1);
        QCOMPARE(src.pushed.first().action, "star");
        const auto left = s.pendingActions(acc);
        QCOMPARE(left.size(), 2);
        QCOMPARE(left[0].attempts, 1);
        QCOMPARE(left[1].attempts, 0);
        src.failActions.clear();
        queue.drain(src, acc, [](auto) {});
        QCOMPARE(src.pushed.size(), 3);
        QCOMPARE(src.pushed[1].action, actions[0].action);
        QCOMPARE(src.pushed[2].action, actions[1].action);
        QCOMPARE(s.pendingActionCount(), 0);
    }
    void rejectedRetryCannotOutliveItsReversal() {
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        ActionQueue queue(s);
        FakeSource src;
        queue.record(acc, art1, "read", 1);
        src.failActions = {"read"};
        src.failureMessage = "network: lost reply";
        queue.drain(src, acc, [](auto) {});
        queue.record(acc, art1, "unread", 2);
        // The retry of the old edit fails permanently, the correction succeeds.
        src.failureMessage = "invalid edit";
        queue.drain(src, acc, [](auto) {});
        QCOMPARE(src.pushed.size(), 1);
        QCOMPARE(src.pushed.last().action, "unread");
        src.failActions.clear();
        queue.drain(src, acc, [](auto) {});
        QCOMPARE(src.pushed.last().action, "unread");
        QCOMPARE(s.pendingActionCount(), 0);
    }
    void rejectsCrossAccountEdits_data() {
        QTest::addColumn<bool>("legacy");
        QTest::newRow("enqueue") << false;
        QTest::newRow("persisted") << true;
    }
    void rejectsCrossAccountEdits() {
        QFETCH(bool, legacy);
        QTemporaryDir dir;
        const auto path = dir.filePath("actions.db");
        Store s; QVERIFY(s.open(path));
        AccountRecord a; a.kind = "freshrss"; a.name = "One";
        const auto owner = rill::AccountFixture::insert(s, a);
        a.name = "Two";
        const auto other = rill::AccountFixture::insert(s, a);
        const auto add = [&](qint64 account) {
            FeedRecord f; f.accountId = account; f.url = "https://example.test/items";
            ArticleRecord item; item.feedId = s.upsertFeed(f); item.title = "Article";
            item.guid = item.remoteId = "shared-id";
            return s.insertRemoteArticle(item);
        };
        const auto valid = add(owner), foreign = add(other);
        QVERIFY(valid && foreign);
        PendingAction p; p.accountId = owner; p.articleId = foreign; p.action = "read";
        if (!legacy) {
            QCOMPARE(s.enqueueAction(p), 0);
        } else {
            {
                auto db = QSqlDatabase::addDatabase("QSQLITE", "legacy-action");
                db.setDatabaseName(path);
                QVERIFY(db.open());
                QSqlQuery q(db);
                for (const auto& action : {"read", "star"}) {
                    q.prepare("INSERT INTO pending_actions(account_id,article_id,action,created_at) VALUES (?,?,?,1)");
                    q.addBindValue(owner); q.addBindValue(foreign); q.addBindValue(action);
                    QVERIFY(q.exec());
                }
            }
            QSqlDatabase::removeDatabase("legacy-action");
        }
        // The malformed account may be signed out indefinitely. Reconcile the owner first.
        s.applyRemoteState(other, {}, {"shared-id"});
        QVERIFY(s.article(foreign)->isRead);
        QVERIFY(s.article(foreign)->isStarred);
        QVERIFY(!s.article(valid)->isRead);
        struct BatchSource : FakeSource { int readBatchSize() const override { return 100; } } src;
        ActionQueue queue(s);
        queue.record(owner, valid, "star", 2);
        queue.drain(src, owner, [](auto) {});
        QCOMPARE(src.pushed.size(), 1);
        QCOMPARE(src.pushed.first().articleId.value_or(0), valid);
        QCOMPARE(s.pendingActionCount(), 0);
    }
    void rejectedReadBatchRetriesIndividuallyAndPreservesOrder() {
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        const auto feed = s.article(art1)->feedId;
        ArticleRecord a; a.feedId = feed; a.title = "Item";
        QList<qint64> ids;
        for (const auto& remote : {"first", "bad", "last"}) {
            a.remoteId = a.guid = remote;
            ids << s.insertRemoteArticle(a);
        }
        struct SourceWithBatch : FakeSource {
            QStringList calls;
            int readBatchSize() const override { return 100; }
            void pushReadBatch(const QStringList& remote, Callback<Unit> done) override {
                calls << remote.join("+");
                done(Result<Unit>::failure("invalid item"));
            }
            void pushAction(const PendingAction& action, const std::optional<ArticleRecord>& item, Callback<Unit> done) override {
                calls << action.action + ":" + item->remoteId;
                done(item->remoteId == "bad" ? Result<Unit>::failure("invalid item") : Result<Unit>::success({}));
            }
        } src;
        ActionQueue q(s);
        QVERIFY(q.recordReads(acc, ids.mid(0, 2), 1));
        q.record(acc, ids.first(), "star", 2);
        q.record(acc, ids.last(), "read", 3);
        std::optional<ActionQueue::DrainResult> result;
        q.drain(src, acc, [&](auto r) { result = r; });
        QVERIFY(result);
        QCOMPARE(src.calls, (QStringList{"first+bad", "read:first", "read:bad", "star:first", "read:last"}));
        QCOMPARE(result->pushed, 3);
        QCOMPARE(result->failed, 1);
        const auto left = s.pendingActions(acc);
        QCOMPARE(left.size(), 1);
        QCOMPARE(left.first().articleId.value_or(0), ids[1]);
        QCOMPARE(left.first().attempts, 1);
    }
    void unreadCorrectionsBatchLikeReads() {
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        const auto feed = s.article(art1)->feedId;
        ArticleRecord a; a.feedId = feed; a.title = "Item";
        QList<qint64> ids;
        for (const auto& remote : {"u1", "u2", "r3", "bad", "u4"}) {
            a.remoteId = a.guid = remote;
            ids << s.insertRemoteArticle(a);
        }
        struct SourceWithBatches : FakeSource {
            QStringList calls;
            int readBatchSize() const override { return 100; }
            int unreadBatchSize() const override { return 100; }
            void pushReadBatch(const QStringList& remote, Callback<Unit> done) override {
                calls << "read-batch:" + remote.join("+");
                done(Result<Unit>::success({}));
            }
            void pushUnreadBatch(const QStringList& remote, Callback<Unit> done) override {
                calls << "unread-batch:" + remote.join("+");
                done(remote.contains("bad") ? Result<Unit>::failure("invalid item") : Result<Unit>::success({}));
            }
            void pushAction(const PendingAction& action, const std::optional<ArticleRecord>& item, Callback<Unit> done) override {
                calls << action.action + ":" + item->remoteId;
                done(item->remoteId == "bad" ? Result<Unit>::failure("invalid item") : Result<Unit>::success({}));
            }
        } src;
        ActionQueue q(s);
        // Undo queues one unread correction per article. A read in between keeps its place.
        QVERIFY(q.recordReads(acc, {ids[0], ids[1]}, 1, false));
        q.record(acc, ids[2], "read", 2);
        QVERIFY(q.recordReads(acc, {ids[3], ids[4]}, 3, false));
        std::optional<ActionQueue::DrainResult> result;
        q.drain(src, acc, [&](auto r) { result = r; });
        QVERIFY(result);
        QCOMPARE(src.calls, (QStringList{"unread-batch:u1+u2", "read:r3", "unread-batch:bad+u4", "unread:bad", "unread:u4"}));
        QCOMPARE(result->pushed, 4);
        QCOMPARE(result->failed, 1);
        QCOMPARE(s.pendingActions(acc).size(), 1);
        // A source without unread batches still gets one edit at a time.
        struct ReadsOnly : FakeSource { int readBatchSize() const override { return 100; } } plain;
        QVERIFY(s.removeActions({s.pendingActions(acc).first().id}));
        QVERIFY(q.recordReads(acc, {ids[0], ids[1]}, 4, false));
        result.reset();
        q.drain(plain, acc, [&](auto r) { result = r; });
        QVERIFY(result);
        QCOMPARE(plain.pushed.size(), 2);
        QCOMPARE(result->pushed, 2);
    }
    void recordsMarkAllRead() {
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        ActionQueue q(s);
        q.recordMarkAllRead(acc, "feed:7", 1234, 1);
        const auto p = s.pendingActions(acc);
        QCOMPARE(p.size(), 1);
        QCOMPARE(p[0].action, "mark_all_read");
        QCOMPARE(p[0].scope, "feed:7|1234");
        QVERIFY(!p[0].articleId.has_value());
    }
    void drainPushesInOrderAndRemoves() {
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        ActionQueue q(s);
        q.record(acc, art1, "read", 1);
        q.record(acc, art2, "star", 2);
        FakeSource src;
        std::optional<ActionQueue::DrainResult> result;
        q.drain(src, acc, [&](ActionQueue::DrainResult r) { result = r; });
        QTRY_VERIFY(result.has_value());
        QCOMPARE(result->pushed, 2);
        QCOMPARE(result->failed, 0);
        QCOMPARE(src.pushed.size(), 2);
        QCOMPARE(src.pushed[0].action, "read");
        QCOMPARE(src.pushed[1].action, "star");
        QCOMPARE(s.pendingActionCount(), 0);
    }
    void drainKeepsFailedAndBumpsAttempts() {
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        ActionQueue q(s);
        q.record(acc, art1, "read", 1);
        q.record(acc, art2, "star", 2);
        FakeSource src;
        src.failActions.insert("star");
        std::optional<ActionQueue::DrainResult> result;
        q.drain(src, acc, [&](ActionQueue::DrainResult r) { result = r; });
        QTRY_VERIFY(result.has_value());
        QCOMPARE(result->pushed, 1);
        QCOMPARE(result->failed, 1);
        const auto left = s.pendingActions(acc);
        QCOMPARE(left.size(), 1);
        QCOMPARE(left[0].action, "star");
        QCOMPARE(left[0].attempts, 1);
    }
    void drainWorksWithAsynchronousSource() {
        // Exercises drainNext's pointer capture across an event-loop turn: unlike the other
        // drain tests, the fake source here completes `done` from a queued QTimer::singleShot,
        // so drainNext must still be reachable via the raw pointer once this frame has returned.
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        ActionQueue q(s);
        q.record(acc, art1, "read", 1);
        q.record(acc, art2, "star", 2);
        FakeSource src;
        src.asyncCompletion = true;
        std::optional<ActionQueue::DrainResult> result;
        q.drain(src, acc, [&](ActionQueue::DrainResult r) { result = r; });
        QTRY_VERIFY(result.has_value());
        QCOMPARE(result->pushed, 2);
        QCOMPARE(result->failed, 0);
        QCOMPARE(src.pushed.size(), 2);
        QCOMPARE(src.pushed[0].action, "read");
        QCOMPARE(src.pushed[1].action, "star");
        QCOMPARE(s.pendingActionCount(), 0);
    }
    void drainWithEmptyQueueCompletes() {
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        ActionQueue q(s);
        FakeSource src;
        std::optional<ActionQueue::DrainResult> result;
        q.drain(src, acc, [&](ActionQueue::DrainResult r) { result = r; });
        QTRY_VERIFY(result.has_value());
        QCOMPARE(result->pushed, 0);
    }
    void dropsPoisonedActions() {
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        ActionQueue q(s);
        q.record(acc, art1, "read", 1);
        q.record(acc, art2, "star", 2);
        const qint64 id = s.pendingActions(acc)[0].id;
        for (int i = 0; i < ActionQueue::kMaxAttempts; ++i) s.bumpActionAttempts(id);
        FakeSource src;
        QSignalSpy pending(&s, &Store::pendingActionsChanged);
        std::optional<ActionQueue::DrainResult> result;
        q.drain(src, acc, [&](ActionQueue::DrainResult r) { result = r; });
        QTRY_VERIFY(result.has_value());
        QCOMPARE(result->dropped, 1);
        QCOMPARE(result->pushed, 1);
        QCOMPARE(src.pushed.size(), 1);
        QCOMPARE(src.pushed[0].action, "star");
        QCOMPARE(s.pendingActionCount(), 0);                              // dropped, not retried
        QVERIFY(pending.count() >= 1);
    }
    void dropsManyPoisonedActionsWithoutRecursing() {
        // Each poisoned action used to cost a synchronous drainNext recursion; 20k blew the stack.
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        s.beginBulk();
        PendingAction p; p.accountId = acc; p.articleId = art1; p.action = "read"; p.attempts = ActionQueue::kMaxAttempts;
        for (int i = 0; i < 20000; ++i) s.enqueueAction(p);
        s.endBulk();
        ActionQueue q(s);
        FakeSource src;
        std::optional<ActionQueue::DrainResult> result;
        q.drain(src, acc, [&](ActionQueue::DrainResult r) { result = r; });
        QTRY_VERIFY(result.has_value());
        QCOMPARE(result->dropped, 20000);
        QCOMPARE(s.pendingActionCount(), 0);
    }
    void synchronousPushesDoNotRecurse() {
        // The Source contract allows a push to complete inside pushAction; the drain must loop, not
        // nest one frame per action.
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        s.beginBulk();
        PendingAction p; p.accountId = acc; p.articleId = art1; p.action = "read";
        for (int i = 0; i < 20000; ++i) s.enqueueAction(p);
        s.endBulk();
        ActionQueue q(s);
        FakeSource src;
        std::optional<ActionQueue::DrainResult> result;
        q.drain(src, acc, [&](ActionQueue::DrainResult r) { result = r; });
        QVERIFY(result.has_value());                                       // finished before drain() returned
        QCOMPARE(result->pushed, 20000);
        QCOMPARE(s.pendingActionCount(), 0);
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
        QCOMPARE(s.pendingActions(acc)[0].attempts, 0);                   // auth failures never count as attempts
        QCOMPARE(result->stoppedOn, "auth: token expired");
    }
    void stopsAtNetworkFailureWithoutBurningAttempts() {
        // Offline, the queue keeps growing (spec §17): ten offline syncs used to poison every queued
        // edit, after which applyRemoteState reverted them locally.
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        ActionQueue q(s);
        q.record(acc, art1, "read", 1);
        q.record(acc, art2, "star", 2);
        FakeSource src;
        src.failActions = {"read", "star"};
        src.failureMessage = "network: Connection refused";
        for (int cycle = 0; cycle < ActionQueue::kMaxAttempts + 2; ++cycle) {
            std::optional<ActionQueue::DrainResult> result;
            q.drain(src, acc, [&](ActionQueue::DrainResult r) { result = r; });
            QTRY_VERIFY(result.has_value());
            QCOMPARE(result->stoppedOn, "network: Connection refused");
            QCOMPARE(result->failed, 1);                                  // stopped at the first one
            QCOMPARE(result->dropped, 0);
        }
        const auto left = s.pendingActions(acc);
        QCOMPARE(left.size(), 2);
        QCOMPARE(left[0].attempts, 0);
        QCOMPARE(left[1].attempts, 0);
        src.failActions.clear();
        std::optional<ActionQueue::DrainResult> result;
        q.drain(src, acc, [&](ActionQueue::DrainResult r) { result = r; });   // back online
        QTRY_VERIFY(result.has_value());
        QCOMPARE(result->pushed, 2);
        QCOMPARE(s.pendingActionCount(), 0);
    }
    void stopsAtKeyringOrSupersededSourceWithoutBurningAttempts_data() {
        QTest::addColumn<QString>("error");
        QTest::addColumn<bool>("current");
        QTest::newRow("locked keyring") << "keyring: Unlock the keyring or sign in again." << true;
        QTest::newRow("account changed") << "Account changed during import. Refresh again." << false;
    }
    void stopsAtKeyringOrSupersededSourceWithoutBurningAttempts() {
        QFETCH(QString, error);
        QFETCH(bool, current);
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        ActionQueue q(s);
        q.record(acc, art1, "read", 1);
        q.record(acc, art2, "star", 2);
        FakeSource src;
        src.failActions = {"read", "star"};
        src.failureMessage = error;
        src.current = current;
        for (int cycle = 0; cycle < ActionQueue::kMaxAttempts + 2; ++cycle) {
            std::optional<ActionQueue::DrainResult> result;
            q.drain(src, acc, [&](ActionQueue::DrainResult r) { result = r; });
            QTRY_VERIFY(result.has_value());
            QCOMPARE(result->stoppedOn, error);
            QCOMPARE(result->failed, 1);
        }
        const auto left = s.pendingActions(acc);
        QCOMPARE(left.size(), 2);
        QCOMPARE(left[0].attempts, 0);
        QCOMPARE(left[1].attempts, 0);
        // The same text from a current source is a definite rejection.
        src.current = true;
        src.failureMessage = "Account changed during import. Refresh again.";
        std::optional<ActionQueue::DrainResult> result;
        q.drain(src, acc, [&](ActionQueue::DrainResult r) { result = r; });
        QTRY_VERIFY(result.has_value());
        QVERIFY(result->stoppedOn.isEmpty());
        QCOMPARE(s.pendingActions(acc)[0].attempts, 1);
    }
    void skipsRowsCoalescedAwayMidDrain_data() {
        QTest::addColumn<bool>("disk");
        QTest::newRow("memory") << false;
        QTest::newRow("file") << true;
    }
    void skipsRowsCoalescedAwayMidDrain() {
        QFETCH(bool, disk);
        QTemporaryDir tmp;
        // The drain snapshots the queue up front: unstarring art2 while "read art1" is on the wire
        // cancels the queued "star art2", which must then not be pushed.
        Store s; QVERIFY(s.open(disk ? tmp.filePath("queue.db") : ":memory:")); seed(s);
        ActionQueue q(s);
        q.record(acc, art1, "read", 1);
        q.record(acc, art2, "star", 2);
        FakeSource src;
        src.onPush = [&](const PendingAction& a) { if (a.action == "read") q.record(acc, art2, "unstar", 3); };
        std::optional<ActionQueue::DrainResult> result;
        q.drain(src, acc, [&](ActionQueue::DrainResult r) { result = r; });
        QTRY_VERIFY(result.has_value());
        QCOMPARE(result->pushed, 1);
        QCOMPARE(src.pushed.size(), 1);
        QCOMPARE(src.pushed[0].action, "read");
        QCOMPARE(s.pendingActionCount(), 0);
    }
    void recordQueuesTheOppositeOfAnActionOnTheWire() {
        // Cancelling the in-flight "star" can't stop the server applying it: queue "unstar" behind it.
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        ActionQueue q(s);
        q.record(acc, art1, "star", 1);
        FakeSource src;
        src.asyncCompletion = true;
        std::optional<ActionQueue::DrainResult> result;
        q.drain(src, acc, [&](ActionQueue::DrainResult r) { result = r; });
        QCOMPARE(src.pushed.size(), 1);                                    // "star" is on the wire
        q.record(acc, art1, "unstar", 2);
        q.record(acc, art1, "unstar", 3);                                  // duplicate of the queued one
        QTRY_VERIFY(result.has_value());
        QCOMPARE(result->pushed, 1);
        auto left = s.pendingActions(acc);
        QCOMPARE(left.size(), 1);
        QCOMPARE(left[0].action, "unstar");

        // Synchronously, too; and re-starring while still in flight just cancels the queued unstar.
        s.removeAction(left[0].id);
        q.record(acc, art2, "read", 4);
        FakeSource sync;
        sync.onPush = [&](const PendingAction& a) {
            if (a.action != "read") return;
            q.record(acc, art2, "unread", 5);
            QCOMPARE(s.pendingActions(acc).size(), 2);
            q.record(acc, art2, "read", 6);
        };
        result.reset();
        q.drain(sync, acc, [&](ActionQueue::DrainResult r) { result = r; });
        QTRY_VERIFY(result.has_value());
        QCOMPARE(sync.pushed.size(), 1);
        QCOMPARE(s.pendingActionCount(), 0);
        q.record(acc, art2, "unread", 7);                                  // nothing in flight any more: plain enqueue
        q.record(acc, art2, "read", 8);                                    // and plain cancel
        QCOMPARE(s.pendingActionCount(), 0);
    }
    void recordCoalescesAgainstTheNewestQueuedAction() {
        // A failed in-flight push leaves both "star" and the "unstar" queued behind it; starring again
        // must cancel the newer "unstar", not stop at the older matching "star".
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        ActionQueue q(s);
        PendingAction p; p.accountId = acc; p.articleId = art1; p.createdAt = 1;
        p.action = "star"; const qint64 star = s.enqueueAction(p);
        p.action = "read"; const qint64 read = s.enqueueAction(p);
        p.action = "unstar"; s.enqueueAction(p);
        q.record(acc, art1, "star", 2);
        QList<qint64> left;
        for (const auto& a : s.pendingActions(acc)) left << a.id;
        QCOMPARE(left, (QList<qint64>{star, read}));
    }
};
QTEST_GUILESS_MAIN(tst_actionqueue)
#include "tst_actionqueue.moc"
