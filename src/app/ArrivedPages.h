#pragma once
#include <QDeadlineTimer>
#include <QHash>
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
//
// A website that does not answer may be gone, or this computer is offline. The attempt counts only when
// something else has answered since the last such failure. That website is asked again only after the
// others had their turn, however many of the pages are its own, and then for another of them.
class ArrivedPages final : public QObject {
    Q_OBJECT
public:
    struct Timing {
        int pauseMs = 1000;                             // between two pages
        QList<qint64> retryS{3600, 86'400, 7 * 86'400}; // after each failed attempt; then never again
        int restMs = 3600'000;                          // after three pages in a row without an answer
    };
    struct Outcome { bool ok = false; QString error; bool answered = false; };
    // opened: someone asked for this page, so its address may be any that a link here may have.
    using Fetch = std::function<void(const rill::Store::ArrivedPage& page, bool opened, std::function<void(const Outcome&)> done)>;

    ArrivedPages(rill::Store& store, LocalNotes& notes, Fetch fetch, const Timing& timing, QObject* parent = nullptr);
    ~ArrivedPages() override;                           // a page under way does not count as tried

    void start();                                       // pages are fetched by themselves from now on
    // What a sync or a refresh found out about the connection. With one, a rest ends.
    void setOnline(bool online);
    // A rule may have saved a link. A rest after pages without an answer goes on.
    void wake();
    // Whether to fetch the pages of other devices as well: only while sync works.
    void setOthers(bool others) { m_others = others; }
    // A page someone opened is fetched at once, whatever happened before. False when it has its text, was
    // saved here or is not a saved page; otherwise finished() follows.
    bool fetchNow(qint64 articleId);
    // For tests: seconds.
    void setClock(std::function<qint64()> clock) { m_clock = std::move(clock); }

signals:
    // Both requests for a page, by itself and for a person, may say so.
    void finished(qint64 articleId, const QString& error);

private:
    struct Attempt { int count = 0; qint64 next = 0; };
    std::optional<Attempt> attempt(const rill::Store::ArrivedPage& page) const;
    void setAttempt(const rill::Store::ArrivedPage& page, const std::optional<Attempt>& value);
    void lookIn(int ms);
    void endRests();
    void look();
    void over(const rill::Store::ArrivedPage& page, const Outcome& outcome);

    rill::Store& m_store;
    LocalNotes& m_notes;
    Fetch m_fetch;
    Timing m_timing;
    std::function<qint64()> m_clock;
    QTimer m_next;
    bool m_started = false, m_others = false;
    bool m_online = false;                              // something answered, and no page has failed to since
    int m_silent = 0;                                   // pages in a row without an answer; at three they rest
    QHash<QString, QDeadlineTimer> m_quiet;             // websites that did not answer: asked again after a rest or once
                                                        // something else answers, and only when all others had their turn
    QSet<QString> m_uncounted;                          // uids whose attempt did not count, until all others had one
    std::optional<rill::Store::ArrivedPage> m_running;  // the page fetched by itself
    std::optional<Attempt> m_before;                    // its entry before this attempt
    QSet<qint64> m_opened;                              // articles fetched because they were opened
};
