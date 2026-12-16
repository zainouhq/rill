#include <QtTest>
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
    void markAllReadSeparatesIndividualEdits() {
        Store s; QVERIFY(s.open(":memory:")); seed(s);
        ActionQueue q(s);
        q.record(acc, art1, "read", 1);
        q.recordMarkAllRead(acc, "all", 2, 2);
        q.record(acc, art1, "unread", 3);
        QCOMPARE(s.pendingActions(acc).last().action, "unread");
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
    void skipsRowsCoalescedAwayMidDrain() {
        // The drain snapshots the queue up front: unstarring art2 while "read art1" is on the wire
        // cancels the queued "star art2", which must then not be pushed.
        Store s; QVERIFY(s.open(":memory:")); seed(s);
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
