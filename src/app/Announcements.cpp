#include "Announcements.h"
#include <QLocale>
#include <QRegularExpression>
#include <QUrl>
#include "Settings.h"
#include "Url.h"
#include "models/FeedTitle.h"

using namespace rill;

namespace {
// Whether a name seems to contain an address, or a part of one of its own addresses that may be secret.
bool holdsAddress(QString name, const QStringList& own) {
    // C: what holds the parts of one together. Not East Asian letters, as those languages write without spaces,
    // unless a login or a host with a path is plain to see.
    static const QRegularExpression address(QStringLiteral("//\\S|:\\S*@(?:C|\\S*\\.)|C@\\S*/\\S|\\S@[\\w.-]+\\.[A-Za-z]{2,}(?::\\d+)?/|\\S[/.]C*\\?\\w|"
                                                           "\\.[A-Za-z]{2,}(?::\\d+)?(?:/\\S*\\?\\S|\\?\\S*=)|[?#]C*=")
                                                .replace(u'C', QStringLiteral("[^\\s\\x{2E80}-\\x{FFEF}]")));
    // Also escaped, more than once if it stood in another address.
    for (int round = 0; round < 4; ++round) {
        // FreshRSS replaces some punctuation by full-width characters.
        name = name.normalized(QString::NormalizationForm_KC);
        if (const auto match = address.match(name); match.hasMatch() || !match.isValid()) return true;
        for (const auto& text : own) {
            const QUrl url(text);
            // glued: the end of an address, however its host is written. On its own, a path may be a name, as /r/linux.
            const auto has = [&name](QString part, bool glued = false) {
                part = part.normalized(QString::NormalizationForm_KC);
                for (auto at = name.indexOf(part, glued ? 1 : 0); at >= 0; at = name.indexOf(part, at + 1))
                    if (!glued || !name[at - 1].isSpace()) return true;
                return false;
            };
            for (const auto& login : {url.userName(QUrl::FullyDecoded), url.password(QUrl::FullyDecoded)})
                if (!login.isEmpty() && has(login + u'@')) return true;
            const auto path = url.path(QUrl::FullyDecoded), query = url.query(QUrl::FullyDecoded);
            if ((path.size() > 1 && has(path, true)) || (!query.isEmpty() && has(u'?' + query))) return true;
        }
        const auto decoded = QUrl::fromPercentEncoding(name.toUtf8());
        if (decoded == name) return false;
        name = decoded;
    }
    return true;
}

// The name in one line, or the host of its first own address for a name that is empty or seems to contain an
// address: that may carry a login or a key, in more ways than can be cut out safely.
QString nameOrHost(const QString& name, const QStringList& own) {
    const auto line = Announcements::plainLine(name);
    if (!line.isEmpty() && !holdsAddress(name.simplified().left(2000) + u'\n' + line, own)) return line;
    QString host;
    for (const auto& address : own) if (host.isEmpty()) host = QUrl(address).host();
    return host;
}
}

Announcements::Announcements(const Store& store, const Settings& settings, std::unique_ptr<Notifier> notifier,
                             std::function<bool()> windowActive, QObject* parent)
    : QObject(parent), m_store(store), m_settings(settings), m_notifier(std::move(notifier)), m_windowActive(std::move(windowActive)) {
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
    // A permission can have come since Rill heard of it, so only the system turns one down for the lack of it.
    if (!m_settings.notifications() || m_notifier->state() == Notifier::State::Unavailable || m_windowActive()) return;
    struct News { qint64 id, feedId; QString title, url; };
    QList<News> news;
    struct Feed { QString name; QStringList addresses; };
    QHash<qint64, Feed> feeds;
    for (const auto& [id, readByRule] : notices) {
        // As it is now: another rule, the server or the person may have read it since it was stored.
        const auto a = m_store.article(id);
        if (!a || (a->isRead && !readByRule) || (a->filtered && !a->isStarred)) continue;
        if (!feeds.contains(a->feedId)) {
            const auto feed = m_store.feed(a->feedId);
            auto& known = feeds[a->feedId];
            if (feed) {
                if (isWebUrl(QUrl(feed->siteUrl))) known.addresses << feed->siteUrl;
                known.addresses << feed->url;
                known.name = displayTitle(*feed);
            }
        }
        news.append({id, a->feedId, a->title, a->url});
    }
    // A feed has one name in all of them, so it must hold nothing of the address of any of its articles.
    for (auto feed = feeds.begin(); feed != feeds.end(); ++feed) {
        auto addresses = feed->addresses;
        for (const auto& n : std::as_const(news)) if (n.feedId == feed.key()) addresses << n.url;
        feed->name = nameOrHost(feed->name, addresses);
    }
    if (news.size() <= kOneByOne) {
        for (const auto& n : std::as_const(news)) {
            const auto& feed = feeds[n.feedId];
            m_notifier->show(feed.name.isEmpty() ? QStringLiteral("Rill") : feed.name, nameOrHost(n.title, QStringList{n.url} + feed.addresses), n.id);
        }
        return;
    }
    QStringList names;
    for (const auto& n : std::as_const(news))
        if (const auto& name = feeds[n.feedId].name; !name.isEmpty() && !names.contains(name)) names << name;
    constexpr int kNames = 4;
    const auto more = names.size() - kNames;
    // One more name takes no more room than saying that there is one more.
    if (more > 1) names = names.mid(0, kNames) << QStringLiteral("%1 more").arg(more);
    const auto last = names.isEmpty() ? QString() : names.takeLast();
    m_notifier->show(QStringLiteral("%1 new articles").arg(QLocale().toString(news.size())),
                     names.isEmpty() ? last : names.join(QStringLiteral(", ")) + QStringLiteral(" and ") + last, 0);
}
