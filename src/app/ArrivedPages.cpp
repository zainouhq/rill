#include "ArrivedPages.h"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QSaveFile>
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
    connect(&m_store, &Store::importReleased, this, [this] { if (!m_next.isActive()) m_next.start(m_timing.pauseMs); });
}

ArrivedPages::~ArrivedPages() {
    if (m_running) setAttempt(*m_running, m_before);
}

std::optional<ArrivedPages::Attempt> ArrivedPages::attempt(const QString& uid) const {
    const auto entry = m_notes.value(kAttempts).value(uid).toArray();
    if (entry.size() != 2) return std::nullopt;
    return Attempt{entry.at(0).toInt(), entry.at(1).toInteger()};
}

void ArrivedPages::setAttempt(const QString& uid, const std::optional<Attempt>& value) {
    auto all = m_notes.value(kAttempts);
    if (value) all[uid] = QJsonArray{value->count, value->next};
    else all.remove(uid);
    m_notes.set(kAttempts, all);
}

void ArrivedPages::setActive(bool active) {
    m_active = active;
    if (active && !m_next.isActive()) m_next.start(0);
}

void ArrivedPages::look() {
    // An import holds the library's writer; importReleased looks again.
    if (!m_active || m_running || m_store.publishingImport()) return;
    const qint64 now = m_clock();
    std::optional<Store::ArrivedPage> page;
    const auto eligible = [&](const QString& uid) {
        if (m_opened.contains(uid)) return false;
        const auto before = attempt(uid);
        return !before || (before->count <= m_timing.retryS.size() && before->next <= now);
    };
    if (!m_store.readLaterArrivedPage(page, eligible) || !page) return;
    m_running = page->uid;
    m_before = attempt(page->uid);
    const int count = m_before ? m_before->count : 0;
    setAttempt(page->uid, Attempt{count + 1, now + m_timing.retryS.value(count)});
    m_fetch(*page, false, [self = QPointer(this), page = *page](const Outcome& outcome) { if (self) self->over(page, outcome); });
}

void ArrivedPages::over(const Store::ArrivedPage& page, const Outcome& outcome) {
    m_running.reset();
    int pause = m_timing.pauseMs;
    if (outcome.unreachable) {
        m_unreachable << std::pair{page.uid, m_before};
        if (m_unreachable.size() >= kOffline) {
            // More likely this computer's connection than each of these sites, so it is not held against them.
            for (const auto& [uid, before] : std::exchange(m_unreachable, {})) setAttempt(uid, before);
            pause = int(std::min<qint64>(qint64(m_timing.offlineMs) << std::min(m_offline++, 6), 86'400'000));
        }
    } else {
        m_unreachable.clear();                          // its site answered, whatever it said
        m_offline = 0;
        if (outcome.ok) setAttempt(page.uid, std::nullopt);
    }
    m_next.start(pause);
    // Someone who opened it meanwhile waits for the request made for them.
    if (!m_opened.contains(page.uid)) emit finished(page.id, outcome.ok ? QString() : outcome.error);
}

bool ArrivedPages::fetchNow(qint64 articleId) {
    std::optional<Store::ArrivedPage> page;
    if (!m_store.readLaterArrivedPage(page, [](const QString&) { return true; }, articleId) || !page) return false;
    if (m_opened.contains(page->uid)) return true;
    m_opened.insert(page->uid);
    m_fetch(*page, true, [self = QPointer(this), page = *page](const Outcome& outcome) {
        if (!self) return;
        self->m_opened.remove(page.uid);
        if (outcome.ok) self->setAttempt(page.uid, std::nullopt);
        emit self->finished(page.id, outcome.ok ? QString() : outcome.error);
    });
    return true;
}
