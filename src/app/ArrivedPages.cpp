#include "ArrivedPages.h"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QSaveFile>
#include <QUrl>
#include <algorithm>

using rill::Store;

namespace {
const QString kAttempts = QStringLiteral("attempts");
}

LocalNotes::LocalNotes(const QString& path) : m_path(path) {
    if (QFile file(m_path); !m_path.isEmpty() && file.open(QIODevice::ReadOnly))
        m_data = QJsonDocument::fromJson(file.readAll()).object();
}

void LocalNotes::set(const QString& key, const QJsonObject& value) {
    if (this->value(key) == value) return;
    if (value.isEmpty()) m_data.remove(key);
    else m_data[key] = value;
    if (m_path.isEmpty()) return;
    QDir().mkpath(QFileInfo(m_path).absolutePath());
    QSaveFile file(m_path);
    if (!file.open(QIODevice::WriteOnly)) return;
    file.write(QJsonDocument(m_data).toJson(QJsonDocument::Compact));
    file.commit();
}

ArrivedPages::ArrivedPages(Store& store, LocalNotes& notes, Fetch fetch, const Timing& timing, QObject* parent)
    : QObject(parent), m_store(store), m_notes(notes), m_fetch(std::move(fetch)), m_timing(timing),
      m_clock([] { return QDateTime::currentSecsSinceEpoch(); }) {
    m_next.setSingleShot(true);
    connect(&m_next, &QTimer::timeout, this, &ArrivedPages::look);
    connect(&m_store, &Store::importReleased, this, [this] { if (m_started && !m_next.isActive()) m_next.start(m_timing.pauseMs); });
}

ArrivedPages::~ArrivedPages() {
    if (m_running) setAttempt(*m_running, m_before);
}

// A link that was deleted and saved again may keep its uid. Its attempts start anew. Versions without rules
// that save did not write the article's id.
std::optional<ArrivedPages::Attempt> ArrivedPages::attempt(const Store::ArrivedPage& page) const {
    const auto entry = m_notes.value(kAttempts).value(page.uid).toArray();
    if (entry.size() < 2 || (entry.size() > 2 ? entry.at(2).toInteger() != page.id : page.byRule)) return std::nullopt;
    return Attempt{entry.at(0).toInt(), entry.at(1).toInteger()};
}

void ArrivedPages::setAttempt(const Store::ArrivedPage& page, const std::optional<Attempt>& value) {
    auto all = m_notes.value(kAttempts);
    if (value) all[page.uid] = QJsonArray{value->count, value->next, page.id};
    else if (attempt(page)) all.remove(page.uid);
    m_notes.set(kAttempts, all);
}

void ArrivedPages::start() {
    m_started = true;
    lookIn(0);
}

void ArrivedPages::setOnline(bool online) {
    m_online = online;
    if (!online) return;
    m_silent = 0;
    endRests();
    if (m_started) lookIn(0);
}

void ArrivedPages::endRests() {
    for (auto& rest : m_quiet) rest = QDeadlineTimer(0);
}

// Never later than planned already.
void ArrivedPages::lookIn(int ms) {
    if (!m_running && (!m_next.isActive() || m_next.remainingTime() > std::max(ms, m_timing.pauseMs))) m_next.start(ms);
}

void ArrivedPages::look() {
    // An import holds the library's writer; importReleased looks again.
    if (m_running || m_store.publishingImport()) return;
    const qint64 now = m_clock();
    qint64 wait = m_timing.restMs;
    bool later = false;
    QSet<QString> uncounted;                            // that could be asked for now
    std::optional<Store::ArrivedPage> page;
    const auto eligible = [&](const Store::ArrivedPage& candidate) {
        if (m_opened.contains(candidate.id) || (!candidate.byRule && !m_others)) return false;
        const auto before = attempt(candidate);
        if (before && before->count > m_timing.retryS.size()) return false;
        if (before && before->next > now) wait = std::min(wait, (before->next - now) * 1000);
        else if (const auto rest = m_quiet.constFind(QUrl(candidate.url).host()); rest != m_quiet.cend())
            wait = std::min(wait, std::max<qint64>(rest->remainingTime(), 0));
        else if (m_uncounted.contains(candidate.uid)) uncounted.insert(candidate.uid);
        else return true;
        later = true;
        return false;
    };
    if (!m_store.readLaterArrivedPage(page, eligible)) return;
    if (!page && !uncounted.isEmpty()) {
        m_uncounted.subtract(uncounted);                // the pages of a quiet website keep their order
        if (!m_store.readLaterArrivedPage(page, eligible)) return;
    }
    if (!page) {
        // All others had their turn.
        if (m_quiet.removeIf([](const auto& website) { return website.value().hasExpired(); })) return look();
        if (later) m_next.start(int(wait));
        return;
    }
    m_running = page;
    m_before = attempt(*page);
    const int count = m_before ? m_before->count : 0;
    setAttempt(*page, Attempt{count + 1, now + m_timing.retryS.value(count)});
    m_fetch(*page, false, [self = QPointer(this), page = *page](const Outcome& outcome) { if (self) self->over(page, outcome); });
}

void ArrivedPages::over(const Store::ArrivedPage& page, const Outcome& outcome) {
    m_running.reset();
    if (outcome.ok) setAttempt(page, std::nullopt);
    else if (!outcome.answered && !m_online) {
        setAttempt(page, m_before);
        m_uncounted.insert(page.uid);
    }
    m_online = outcome.answered;
    m_silent = m_online ? 0 : m_silent + 1;
    if (m_online) endRests();
    else m_quiet[QUrl(page.url).host()] = QDeadlineTimer(m_timing.restMs);
    const bool rest = m_silent && m_silent % 3 == 0;
    m_next.start(rest ? m_timing.restMs : m_timing.pauseMs);
    // Someone who opened it meanwhile waits for the request made for them, or has read what it brought.
    if (!std::exchange(m_shown, false) && !m_opened.contains(page.id)) emit finished(page.id, outcome.ok ? QString() : outcome.error);
}

bool ArrivedPages::fetchNow(qint64 articleId) {
    std::optional<Store::ArrivedPage> page;
    if (!m_store.readLaterArrivedPage(page, [](const auto&) { return true; }, articleId) || !page) return false;
    if (m_opened.contains(page->id)) return true;
    m_opened.insert(page->id);
    m_fetch(*page, true, [self = QPointer(this), page = *page](const Outcome& outcome) {
        if (!self) return;
        self->m_opened.remove(page.id);
        if (outcome.ok) {
            self->setAttempt(page, std::nullopt);
            if (self->m_running && self->m_running->id == page.id) self->m_shown = true;
        }
        self->lookIn(self->m_timing.restMs);            // it may have been left out while it was open
        emit self->finished(page.id, outcome.ok ? QString() : outcome.error);
    });
    return true;
}
