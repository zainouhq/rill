#include <QtTest>
#include "Url.h"
#include "sources/SubscriptionBatch.h"
using namespace rill;
using State = SubscriptionBatch::Outcome::State;

class tst_subscriptionbatch : public QObject {
    Q_OBJECT
    static SubscriptionChange change(const QString& url, const QString& category = {}, const QStringList& way = {}) {
        SubscriptionChange c{SubscriptionChange::Kind::Subscribe};
        c.url = url;
        c.category = category;
        for (const auto& hop : way) c.redirectHashes << subscriptionHash(QUrl(hop));
        if (!way.isEmpty()) c.resolvedUrlHash = c.redirectHashes.last();
        return c;
    }
    static SubscriptionSnapshot listing(const QList<std::pair<QString, QString>>& feeds) {   // address, category
        SubscriptionSnapshot s;
        for (const auto& [url, category] : feeds) {
            FeedRecord f;
            f.remoteId = "feed/" + url;
            f.url = url;
            s.feeds << f;
            if (category.isEmpty()) continue;
            const auto id = "user/-/label/" + category;
            s.feedFolderRemoteIds.insert(f.remoteId, id);
            if (std::any_of(s.folders.cbegin(), s.folders.cend(), [&](const FolderRecord& r) { return r.remoteId == id; })) continue;
            FolderRecord folder;
            folder.remoteId = id;
            folder.title = category;
            s.folders << folder;
        }
        return s;
    }

private slots:
    void recognizesAFeedAnywhereAlongItsRedirects() {
        SubscriptionBatch batch;
        QVERIFY(!batch.covers({}));
        batch.setListing(listing({{"https://a.test/middle", {}}, {"https://a.test/ü", {}}}));
        QVERIFY(batch.lists(change("https://a.test/start", {}, {"https://a.test/middle", "https://a.test/end"})));
        QVERIFY(batch.lists(change("https://A.test:443/middle#top")));
        QVERIFY(batch.lists(change("https://a.test/%C3%BC")));
        QVERIFY(!batch.lists(change("https://a.test/start", {}, {"https://a.test/end"})));
        // Once added, every address on the way leads to the feed.
        batch.add(change("https://b.test/one", {}, {"https://b.test/two", "https://b.test/three"}), {}, {});
        QVERIFY(batch.lists(change("https://b.test/two")));
        QVERIFY(batch.lists(change("https://b.test/other", {}, {"https://b.test/one", "https://b.test/x"})));
        QVERIFY(batch.lists(change("https://b.test/other", {}, {"https://b.test/three"})));
        // Two feeds may pass the same page and still differ.
        QVERIFY(!batch.lists(change("https://b.test/other", {}, {"https://b.test/two", "https://b.test/four"})));
        // A new run knows only what it lists.
        batch.start();
        QVERIFY(!batch.lists(change("https://b.test/two")));
        QVERIFY(!batch.lists(change("https://a.test/middle")));
    }
    void coversFeedsItAdded() {
        SubscriptionBatch batch;
        batch.setListing(listing({{"https://a.test/1", {}}}));
        QVERIFY(batch.covers({"feed/https://a.test/1"}));
        QVERIFY(!batch.covers({"7"}));
        batch.add(change("https://a.test/2"), "7", {});
        QVERIFY(batch.covers({"feed/https://a.test/1", "7"}));
        batch.dropListing();
        QVERIFY(!batch.covers({}));
    }
    void settlesByWhatTheServerHolds() {
        SubscriptionBatch batch;
        batch.setListing(listing({{"https://known.test/", {}}}));
        const auto known = change("https://known.test/"), fresh = change("https://fresh.test/", "Tech"),
                   moved = change("https://moved.test/", "Tech"), loose = change("https://loose.test/", "Tech"),
                   refused = change("https://refused.test/"), raced = change("https://raced.test/"), gone = change("https://gone.test/");
        for (const auto& c : {fresh, moved, loose}) batch.add(c, {}, {});
        batch.add(gone, "9", {});
        const auto out = batch.settle({known, fresh, moved, loose, refused, raced, gone},
                                      listing({{"https://known.test/", {}}, {"https://fresh.test/", "tech"}, {"https://moved.test/", "News"},
                                               {"https://loose.test/", {}}, {"https://raced.test/", {}}}));
        QCOMPARE(out[0].state, State::Existing);
        QCOMPARE(out[1].state, State::Added);
        QVERIFY(!out[1].elsewhere);            // servers may compare category names without regard to case
        QCOMPARE(out[2].state, State::Added);
        QCOMPARE(out[2].elsewhere.value_or("-"), "News");
        QCOMPARE(out[3].elsewhere.value_or("-"), "");
        QCOMPARE(out[4].state, State::Missing);
        QCOMPARE(out[5].state, State::Existing);   // another client's: this run's request was refused
        QCOMPARE(out[6].state, State::Missing);    // removed again by another client
    }
    void countsALateFeedAsAdded() {
        SubscriptionBatch batch;
        batch.setListing(listing({{"https://known.test/", {}}}));
        const auto late = change("https://late.test/", "Tech"), never = change("https://never.test/"), known = change("https://known.test/");
        for (const auto& c : {late, never, known}) batch.lost(c);
        QVERIFY(!batch.lists(late));
        const auto out = batch.settle({late, never, known}, listing({{"https://known.test/", {}}, {"https://late.test/", "News"}}));
        QCOMPARE(out[0].state, State::Added);
        QCOMPARE(out[0].elsewhere.value_or("-"), "News");
        QCOMPARE(out[1].state, State::Missing);
        QCOMPARE(out[2].state, State::Existing);
    }
    void explainsAliasesOfAFeedKeptUnderAnUnknownAddress() {
        SubscriptionBatch batch;
        batch.setListing({});
        const auto first = change("https://a.test/1", {}, {"https://a.test/end"}), alias = change("https://a.test/2", {}, {"https://a.test/end"});
        batch.add(first, {}, {});
        QVERIFY(batch.lists(alias));
        auto out = batch.settle({alias, first}, listing({{"https://elsewhere.test/", {}}}));
        QCOMPARE(out[0].state, State::Existing);
        QCOMPARE(out[1].state, State::Added);
        out = batch.settle({alias, first}, {});
        QCOMPARE(out[0].state, State::Missing);
        QCOMPARE(out[1].state, State::Missing);
    }
    void explainsConfirmedFeedsKeptUnderAnotherAddress() {
        SubscriptionBatch batch;
        batch.setListing(listing({{"https://old.test/", {}}}));
        const auto one = change("https://one.test/", "Tech"), two = change("https://two.test/");
        batch.add(one, {}, {});
        // The only new feed is the one FreshRSS confirmed, whatever its address.
        auto out = batch.settle({one}, listing({{"https://old.test/", {}}, {"https://elsewhere.test/", "News"}}));
        QCOMPARE(out[0].state, State::Added);
        QCOMPARE(out[0].elsewhere.value_or("-"), "News");
        // No new feed at all: not confirmed.
        out = batch.settle({one}, listing({{"https://old.test/", {}}}));
        QCOMPARE(out[0].state, State::Missing);
        // Fewer new feeds than confirmations: nothing says which one is missing, so claim neither.
        batch.add(two, {}, {});
        out = batch.settle({one, two}, listing({{"https://old.test/", {}}, {"https://elsewhere.test/", {}}}));
        QCOMPARE(out[0].state, State::Missing);
        QCOMPARE(out[1].state, State::Missing);
        // A refused request is never explained by someone else's new feed.
        const auto refused = change("https://refused.test/");
        out = batch.settle({refused}, listing({{"https://old.test/", {}}, {"https://elsewhere.test/", {}}}));
        QCOMPARE(out[0].state, State::Missing);
    }
    void reportsOnlyItsOwnEmptyCategories() {
        SubscriptionBatch batch;
        batch.setListing({});
        batch.addCategory("user/-/label/Lab", "Lab");
        batch.addCategory("user/-/label/Used", "Used");
        auto now = listing({{"https://a.test/", "Used"}});
        for (const char* name : {"Lab", "Theirs"}) {
            FolderRecord folder;
            folder.title = name;
            folder.remoteId = QStringLiteral("user/-/label/") + name;
            now.folders << folder;
        }
        QCOMPARE(batch.emptyCategories(now), QStringList{"Lab"});
        // Without a listing, only a confirmed feed shows that a category is in use.
        QCOMPARE(batch.unfilledCategories(), (QStringList{"Lab", "Used"}));
        batch.add(change("https://a.test/"), "7", "user/-/label/Used");
        QCOMPARE(batch.unfilledCategories(), QStringList{"Lab"});
        // Remembered for a retry. Gone once someone removes it.
        batch.start();
        QCOMPARE(batch.emptyCategories(now), QStringList{"Lab"});
        QVERIFY(batch.emptyCategories(listing({{"https://a.test/", "Used"}})).isEmpty());
    }
};

QTEST_GUILESS_MAIN(tst_subscriptionbatch)
#include "tst_subscriptionbatch.moc"
