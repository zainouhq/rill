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
        QCOMPARE(s.pendingActions(acc)[0].attempts, 0);                   // auth failures never count as attempts
        QCOMPARE(result->stoppedOn, "auth: token expired");
    }
};
QTEST_GUILESS_MAIN(tst_actionqueue)
#include "tst_actionqueue.moc"
