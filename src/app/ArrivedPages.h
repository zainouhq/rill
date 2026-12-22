#pragma once
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QTimer>
#include <functional>
#include "store/Store.h"

// A small JSON file of things that may be lost: at worst an attempt or a notice is repeated. Without a
// path it lives in memory only.
class LocalNotes {
public:
    explicit LocalNotes(const QString& path = {});
    QJsonObject value(const QString& key) const { return m_data.value(key).toObject(); }
    void set(const QString& key, const QJsonObject& value);

private:
    QString m_path;
    QJsonObject m_data;
};

// Gets the text of Read Later pages that another device saved: sync carries links, not pages. One at a
// time with a pause between them, the latest first, so a large first sync neither floods the websites
// nor holds up a page the person opens. Which pages wait is read from the library each time, so
// quitting loses nothing. An attempt is written down before it starts: a page that fails, or that
// crashes the app, is tried again hours and days later and then left as a link.
class ArrivedPages final : public QObject {
    Q_OBJECT
public:
    struct Timing {
        int pauseMs = 1000;                             // between two pages
        int offlineMs = 15 * 60'000;                    // after kOffline sites in a row did not answer; doubles
        QList<qint64> retryS{3600, 86'400, 7 * 86'400}; // after each failed attempt; then never again
    };
    struct Outcome { bool ok = false, unreachable = false; QString error; };
    // opened: someone asked for this page, so its address may be any that a link here may have.
    using Fetch = std::function<void(const rill::Store::ArrivedPage& page, bool opened, std::function<void(const Outcome&)> done)>;
    static constexpr int kOffline = 3;

    ArrivedPages(rill::Store& store, LocalNotes& notes, Fetch fetch, const Timing& timing, QObject* parent = nullptr);
    ~ArrivedPages() override;                           // a page under way does not count as tried

    // Whether pages are fetched by themselves: while the location answers. Turning it on starts a look.
    void setActive(bool active);
    // A page someone opened is fetched at once, whatever happened before. False when it has its text, was
    // saved here or is not a saved page; otherwise finished() follows.
    bool fetchNow(qint64 articleId);
    // For tests: seconds.
    void setClock(std::function<qint64()> clock) { m_clock = std::move(clock); }

signals:
    void finished(qint64 articleId, const QString& error);

private:
    struct Attempt { int count = 0; qint64 next = 0; };
    std::optional<Attempt> attempt(const QString& uid) const;
    void setAttempt(const QString& uid, const std::optional<Attempt>& value);
    void look();
    void over(const rill::Store::ArrivedPage& page, const Outcome& outcome);

    rill::Store& m_store;
    LocalNotes& m_notes;
    Fetch m_fetch;
    Timing m_timing;
    std::function<qint64()> m_clock;
    QTimer m_next;
    bool m_active = false;
    std::optional<QString> m_running;                   // the uid fetched by itself
    std::optional<Attempt> m_before;                    // its entry before this attempt
    QSet<QString> m_opened;                             // uids fetched because they were opened
    QList<std::pair<QString, std::optional<Attempt>>> m_unreachable;   // in a row, with their earlier entries
    int m_offline = 0;                                  // pauses in a row
};
