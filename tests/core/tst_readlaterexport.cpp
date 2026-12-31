#include <QtTest>
#include <QSqlQuery>
#include "ReadLaterPeer.h"

// The Read Later export, and which pages wait for their text (RILL-58).

using namespace rill;
using namespace rill::readlater;

namespace {
constexpr qint64 kStart = 1'797'724'800'000;        // 2026-12-20T00:00:00Z
const QString kOne = QStringLiteral("https://example.org/one");
const QString kTwo = QStringLiteral("https://example.org/two");
const QString kThree = QStringLiteral("https://example.org/three");

bool exchange(Peer& from, const QString& device, Peer& to) {
    for (const auto& segment : from.publish())
        if (!to.store.applyReadLaterSegment(device, segment).ok) return false;
    return true;
}
QJsonObject exported(const Store& store) {
    const auto out = store.readLaterExport();
    return out ? exportLibrary(out->view) : QJsonObject{};
}
QJsonObject item(const QJsonObject& json, const QString& url) {
    for (const auto& i : json.value("items").toArray()) if (i.toObject()["url"].toString() == url) return i.toObject();
    return {};
}
QJsonObject highlight(const QJsonObject& item, int at = 0) { return item["highlights"].toArray().at(at).toObject(); }
// A write by a program that is not this Store: it leaves the mark and no op.
bool behindItsBack(const Peer& peer, const QString& sql) {
    bool ok = false;
    {
        auto db = QSqlDatabase::addDatabase("QSQLITE", "other");
        db.setDatabaseName(peer.path());
        if (db.open()) {
            QSqlQuery q(db);
            ok = q.exec("PRAGMA foreign_keys = ON") && q.exec(sql);
        }
    }
    QSqlDatabase::removeDatabase("other");
    return ok;
}
}

class TstReadLaterExport : public QObject {
    Q_OBJECT
    qint64 wall = kStart;
private slots:
    void init() { wall = kStart; }

    void aLibraryThatNeverSynced() {
        Peer a(&wall);
        QVERIFY(a.open());
        QVERIFY(a.save(kOne, "One") && a.tag(kOne, "news") && a.tag(kOne, "Later") && a.star(kOne));
        QVERIFY(a.highlight(kOne, "second", 20, "a note") && a.highlight(kOne, "first", 3));
        QVERIFY(a.save(kTwo) > 0 && a.read(kTwo));
        const auto out = exported(a.store);
        QCOMPARE(out.value("format").toString(), QStringLiteral("rill-readlater-export"));
        QCOMPARE(out.value("version").toInt(), 1);
        QCOMPARE(out.value("items").toArray().size(), 2);
        QCOMPARE(out.value("recovered_notes").toArray(), QJsonArray());
        const auto one = item(out, kOne), two = item(out, kTwo);
        QCOMPARE(one["title"].toString(), QStringLiteral("One"));
        QCOMPARE(one["saved_at"].toInteger(), kStart);
        QVERIFY(one["starred"].toBool() && !one["read"].toBool());
        QCOMPARE(one["tags"].toArray(), (QJsonArray{"Later", "news"}));
        QCOMPARE(one["highlights"].toArray().size(), 2);
        QCOMPARE(highlight(one, 0)["quote"].toString(), QStringLiteral("first"));
        QVERIFY(highlight(one, 0)["note"].isNull());
        QCOMPARE(highlight(one, 1)["note"].toString(), QStringLiteral("a note"));
        QVERIFY(!one["uid"].toString().isEmpty());
        // Without a title the link stands for it, and no page text is exported.
        QCOMPARE(two["title"].toString(), kTwo);
        QVERIFY(two["read"].toBool());
        QVERIFY(!canonical(out).contains("BODY-MARKER"));
        // The command reads a snapshot, never the library itself.
        Store snapshot;
        QVERIFY(snapshot.openSnapshot(a.path()));
        QCOMPARE(exported(snapshot), out);
    }

    // The same on every synced device, with everything each of them would lose without it.
    void twoDevices() {
        Peer a(&wall), b(&wall);
        QVERIFY(a.open() && b.open());
        QVERIFY(a.store.enableReadLaterSync("aaa") && b.store.enableReadLaterSync("bbb"));
        QVERIFY(a.save(kOne, "One") && a.highlight(kOne, "quote", 5, "from a") && a.save(kTwo, "Two") && a.highlight(kTwo, "other"));
        QVERIFY(exchange(a, "aaa", b));
        QCOMPARE(exported(a.store), exported(b.store));
        // Two edits of one note at once, and a note made where the other device deletes the item.
        QVERIFY(a.note(kOne, "quote", "edit by a") && b.note(kOne, "quote", "edit by b"));
        QVERIFY(a.remove(kTwo) && b.note(kTwo, "other", "unseen"));
        QVERIFY(exchange(a, "aaa", b) && exchange(b, "bbb", a));
        const auto out = exported(a.store);
        QCOMPARE(exported(b.store), out);
        QCOMPARE(out, exportLibrary(*a.store.readLaterSyncView()));
        const auto quote = highlight(item(out, kOne));
        QCOMPARE(QSet<QString>({quote["note"].toString(), quote["conflicts"].toArray().at(0).toString()}),
                 (QSet<QString>{"edit by a", "edit by b"}));
        QCOMPARE(item(out, kTwo), QJsonObject());
        const auto recovered = out["recovered_notes"].toArray().at(0).toObject();
        QCOMPARE(recovered["url"].toString(), kTwo);
        QCOMPARE(recovered["notes"].toArray().at(0).toObject()["note"].toString(), QStringLiteral("unseen"));
        // Turning sync off keeps the recovered notes, and so does the export.
        QVERIFY(a.store.disconnectReadLater());
        QCOMPARE(exported(a.store), out);
    }

    // What the tables hold and the merge does not is exported too.
    void whatSyncDoesNotCarry() {
        Peer a(&wall);
        QVERIFY(a.open());
        const QString local = QStringLiteral("ftp://example.org/file"), title(2000, 'x');
        QVERIFY(a.save(kOne, title) && a.save(kTwo, "Two") && a.highlight(kTwo, "gone") && a.save(kThree, "Three"));
        QVERIFY(a.highlight(kOne, "kept", 1, "before"));
        QVERIFY(a.store.enableReadLaterSync("aaa"));
        QVERIFY(a.save(local, "A file") && a.highlight(local, "in a file", 0, "local note"));
        // A star, an edited note and two deletions that no op has carried yet.
        QVERIFY(behindItsBack(a, "UPDATE articles SET is_starred = 1 WHERE guid = '" + kOne + "'"));
        QVERIFY(behindItsBack(a, "UPDATE highlights SET note = 'after' WHERE quote = 'kept'"));
        QVERIFY(behindItsBack(a, "DELETE FROM highlights WHERE quote = 'gone'"));
        QVERIFY(behindItsBack(a, "DELETE FROM articles WHERE guid = '" + kThree + "'"));
        const auto out = exported(a.store);
        QCOMPARE(item(out, kOne)["title"].toString(), title);
        QVERIFY(item(out, kOne)["starred"].toBool());
        QCOMPARE(highlight(item(out, kOne))["note"].toString(), QStringLiteral("after"));
        QCOMPARE(item(out, kTwo)["title"].toString(), QStringLiteral("Two"));
        QCOMPARE(item(out, kTwo)["highlights"].toArray(), QJsonArray());
        QCOMPARE(item(out, kThree), QJsonObject());
        QCOMPARE(item(out, local)["title"].toString(), QStringLiteral("A file"));
        QCOMPARE(highlight(item(out, local))["note"].toString(), QStringLiteral("local note"));
        QCOMPARE(a.store.readLaterExport()->unreadable, 0);
    }

    // A copy too long for the note it conflicts with is shown nowhere on the item. Editing the note
    // does not touch it, and the export has it before and after that edit is journaled.
    void aCopyTheNoteCannotShow() {
        Peer a(&wall), b(&wall);
        QVERIFY(a.open() && b.open());
        QVERIFY(a.store.enableReadLaterSync("aaa") && b.store.enableReadLaterSync("bbb"));
        QVERIFY(a.save(kOne, "One") && a.highlight(kOne, "quote", 0, "start") && exchange(a, "aaa", b));
        const QString longA(9000, 'a'), longB(9000, 'b');
        QVERIFY(a.note(kOne, "quote", longA));
        wall += 1000;
        QVERIFY(b.note(kOne, "quote", longB));
        QVERIFY(exchange(a, "aaa", b) && exchange(b, "bbb", a));
        const auto quote = [&] { return highlight(item(exported(a.store), kOne)); };
        QCOMPARE(a.store.highlight(a.highlightId(kOne, "quote"))->note, longB);
        QCOMPARE(quote()["conflicts"].toArray(), QJsonArray{longA});
        QVERIFY(behindItsBack(a, "UPDATE highlights SET note = 'short'"));
        QCOMPARE(quote()["note"].toString(), QStringLiteral("short"));
        QCOMPARE(quote()["conflicts"].toArray(), QJsonArray{longA});
        QVERIFY(a.store.journalReadLater());
        QCOMPARE(QSet<QString>({quote()["note"].toString(), quote()["conflicts"].toArray().at(0).toString()}),
                 (QSet<QString>{"short", longA}));
    }

    // One damaged record costs its recovered notes, which is said, and nothing else.
    void anUnreadableRecord() {
        Peer a(&wall);
        QVERIFY(a.open() && a.store.enableReadLaterSync("aaa"));
        QVERIFY(a.save(kOne, "One") && a.highlight(kOne, "quote", 0, "a note") && a.save(kTwo, "Two"));
        QVERIFY(behindItsBack(a, "UPDATE readlater_sync_records SET record = 'broken' WHERE url = '" + kOne + "'"));
        const auto out = a.store.readLaterExport();
        QVERIFY(out);
        QCOMPARE(out->unreadable, 1);
        const auto json = exportLibrary(out->view);
        QCOMPARE(json["items"].toArray().size(), 2);
        QCOMPARE(highlight(item(json, kOne))["note"].toString(), QStringLiteral("a note"));
        QVERIFY(!a.store.readLaterSyncView());
    }

    // Nor does a tag whose stored label cannot be read. An edit still leaves such a library alone.
    void anUnreadableLabel() {
        Peer a(&wall);
        QVERIFY(a.open() && a.store.enableReadLaterSync("aaa"));
        QVERIFY(a.save(kOne, "One") && a.tag(kOne, "Home") && a.tag(kOne, "Trip"));
        QVERIFY(behindItsBack(a, "UPDATE readlater_sync_labels SET label = 'broken' WHERE key = 'home'"));
        const auto out = a.store.readLaterExport();
        QVERIFY(out);
        QCOMPARE(item(exportLibrary(out->view), kOne)["tags"].toArray(), (QJsonArray{"Home", "Trip"}));
        const auto unsent = a.store.readLaterUnsent();
        QVERIFY(a.star(kOne));
        a.store.journalReadLater();
        QCOMPARE(a.store.readLaterUnsent(), unsent);
        QCOMPARE(a.store.readLaterExport()->view.items.size(), 1);
    }

    void pagesFromOtherDevicesWaitForTheirText() {
        Peer a(&wall), b(&wall);
        QVERIFY(a.open() && b.open());
        const QString failed = QStringLiteral("https://example.org/failed");
        std::optional<Store::ArrivedPage> page;
        const auto any = [](const Store::ArrivedPage&) { return true; };
        QVERIFY(b.save(failed) > 0);                                // a page this library could not fetch
        QVERIFY(b.store.readLaterArrivedPage(page, any) && !page);  // sync was never on
        QVERIFY(a.store.enableReadLaterSync("aaa") && b.store.enableReadLaterSync("bbb"));
        QVERIFY(b.save(kThree) > 0);                                // saved on both devices
        QVERIFY(a.save(kOne, "One") && a.save(kThree, "Three"));
        wall += 5000;
        QVERIFY(a.save(kTwo) > 0);
        QVERIFY(exchange(a, "aaa", b));
        QVERIFY(b.store.readLaterArrivedPage(page, any) && page);
        QCOMPARE(page->url, kTwo);                                  // the latest one first
        QCOMPARE(page->id, b.article(kTwo));
        QCOMPARE(page->title, kTwo);
        QCOMPARE(page->uid, *b.store.savedItemUid(page->id));
        const auto newest = page->uid;
        const auto others = [&](const Store::ArrivedPage& p) { return p.uid != newest; };
        QVERIFY(b.store.readLaterArrivedPage(page, others) && page);
        QCOMPARE(page->url, kOne);
        QCOMPARE(page->title, QStringLiteral("One"));
        // The page someone opened, wherever it is in the list; never one that was saved here.
        QVERIFY(b.store.readLaterArrivedPage(page, any, b.article(kOne)) && page);
        QCOMPARE(page->url, kOne);
        QVERIFY(b.store.readLaterArrivedPage(page, any, b.article(kThree)) && !page);
        QVERIFY(b.store.readLaterArrivedPage(page, any, b.article(failed)) && !page);
        b.store.setReadLaterContent(b.article(kOne), {}, {}, "<p>text</p>");
        QVERIFY(b.store.readLaterArrivedPage(page, others) && !page);
        QVERIFY(a.store.readLaterArrivedPage(page, any) && !page);  // it made them all
    }
};

QTEST_GUILESS_MAIN(TstReadLaterExport)
#include "tst_readlaterexport.moc"
