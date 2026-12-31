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

// Gets the text of Read Later pages that a rule or another device saved: both store only the link. One at a
// time with a pause between them, the latest first, so a large first sync neither floods the websites
// nor holds up a page the person opens. Which pages wait is read from the library each time, so
// quitting loses nothing. An attempt is written down before it starts: a page that fails, or that
// crashes the app, is tried again hours and days later and then left as a link.
class ArrivedPages final : public QObject {
    Q_OBJECT
public:
    struct Timing {
        int pauseMs = 1000;                             // between two pages
        QList<qint64> retryS{3600, 86'400, 7 * 86'400}; // after each failed attempt; then never again
    };
    struct Outcome { bool ok = false; QString error; };
    // opened: someone asked for this page, so its address may be any that a link here may have.
    using Fetch = std::function<void(const rill::Store::ArrivedPage& page, bool opened, std::function<void(const Outcome&)> done)>;

    ArrivedPages(rill::Store& store, LocalNotes& notes, Fetch fetch, const Timing& timing, QObject* parent = nullptr);
    ~ArrivedPages() override;                           // a page under way does not count as tried

    // Whether pages are fetched by themselves: not while this computer is offline, which would use up their
    // attempts. Turning it on starts a look.
    void setActive(bool active);
    // For when nothing else will tell whether there is a connection: goes on for as long as pages arrive.
    void tryConnection();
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
    bool m_untested = false;                            // active, but the first failure ends it
    std::optional<QString> m_running;                   // the uid fetched by itself
    std::optional<Attempt> m_before;                    // its entry before this attempt
    QSet<QString> m_opened;                             // uids fetched because they were opened
};
