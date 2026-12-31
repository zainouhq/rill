#include "Announcements.h"
#include <QLocale>
#include <QRegularExpression>
#include <QUrl>
#include "Logins.h"
#include "Settings.h"
#include "models/FeedTitle.h"

using namespace rill;

Announcements::Announcements(const Store& store, const Settings& settings, std::unique_ptr<Notifier> notifier,
                             std::function<bool()> windowActive, QObject* parent)
    : QObject(parent), m_store(store), m_settings(settings), m_notifier(std::move(notifier)), m_windowActive(std::move(windowActive)) {
    connect(m_notifier.get(), &Notifier::availableChanged, this, &Announcements::availableChanged);
    connect(m_notifier.get(), &Notifier::chosen, this, [this](qint64 id) {
        if (id) emit articleChosen(id); else emit summaryChosen();
    });
}

QString Announcements::plainLine(const QString& text) {
    constexpr int kMax = 200;
    QString line;
    for (const QChar c : text) {
        const auto category = c.category();
        if (category == QChar::Other_Control || category == QChar::Separator_Line || category == QChar::Separator_Paragraph) line += u' ';
        // Marks that turn the direction of what follows could show a title as another one.
        else if (!(c >= u'\u202A' && c <= u'\u202E') && !(c >= u'\u2066' && c <= u'\u2069')) line += c;
    }
    line = line.simplified();
    if (line.size() <= kMax) return line;
    line.truncate(kMax - 1);
    if (line.back().isHighSurrogate()) line.chop(1);
    return line.trimmed() + u'…';
}

void Announcements::announce(const QList<RuleNotice>& notices) {
    if (!m_settings.notifications() || !m_notifier->available() || m_windowActive()) return;
    struct News { qint64 id; QString title, feed; };
    QList<News> news;
    QHash<qint64, QString> feeds;
    // An address in a name may carry a login or a key. Far more than is shown is enough to find them.
    const auto name = [](const QString& title, const QStringList& addresses) {
        static const QRegularExpression query(QStringLiteral("([^\\s?#]*[/.][^\\s?#]*)[?#]\\S*=\\S*"));
        return plainLine(titleWithoutLogin(title.left(2000), addresses).replace(query, QStringLiteral("\\1")));
    };
    for (const auto& [id, readByRule] : notices) {
        // As it is now: another rule, the server or the person may have read it since it was stored.
        const auto a = m_store.article(id);
        if (!a || (a->isRead && !readByRule) || (a->filtered && !a->isStarred)) continue;
        if (!feeds.contains(a->feedId)) {
            const auto feed = m_store.feed(a->feedId);
            feeds[a->feedId] = feed ? name(displayTitle(*feed), {feed->url, feed->siteUrl}) : QString();
        }
        const auto title = name(a->title, {a->url});
        news.append({id, title.isEmpty() ? QUrl(a->url).host() : title, feeds[a->feedId]});
    }
    if (news.size() <= kOneByOne) {
        for (const auto& n : std::as_const(news)) m_notifier->show(n.feed.isEmpty() ? QStringLiteral("Rill") : n.feed, n.title, n.id);
        return;
    }
    QStringList names;
    for (const auto& n : std::as_const(news)) if (!n.feed.isEmpty() && !names.contains(n.feed)) names << n.feed;
    constexpr int kNames = 4;
    const auto more = names.size() - kNames;
    // One more name takes no more room than saying that there is one more.
    if (more > 1) names = names.mid(0, kNames) << QStringLiteral("%1 more feeds").arg(more);
    const auto last = names.isEmpty() ? QString() : names.takeLast();
    m_notifier->show(QStringLiteral("%1 new articles").arg(QLocale().toString(news.size())),
                     names.isEmpty() ? last : names.join(QStringLiteral(", ")) + QStringLiteral(" and ") + last, 0);
}
