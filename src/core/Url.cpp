#include "Url.h"
#include <QCryptographicHash>
#include <QRegularExpression>

namespace rill {

bool isWebUrl(const QUrl& url) {
    if (!url.isValid() || url.isRelative()) return false;
    const QString scheme = url.scheme().toLower();
    return (scheme == QLatin1String("http") || scheme == QLatin1String("https")) && !url.host().isEmpty();
}

QUrl normalizeWebUrl(const QString& input) {
    QString s = input.trimmed();
    if (s.startsWith(QLatin1String("feed://"), Qt::CaseInsensitive)) s = QStringLiteral("https://") + s.mid(7);
    else if (s.startsWith(QLatin1String("feed:"), Qt::CaseInsensitive)) s = s.mid(5);
    // QUrl::scheme() misreads "host:port" (dots are legal in scheme names), so test for "://". A
    // "word:" prefix not followed by a port number is some other scheme (mailto:, javascript:, data:),
    // which prepending https:// would turn into a user name; refuse it instead.
    if (!s.isEmpty() && !s.contains(QLatin1String("://"))) {
        static const QRegularExpression otherScheme(QStringLiteral("^[A-Za-z][A-Za-z0-9+.-]*:(?![0-9])"));
        if (otherScheme.match(s).hasMatch()) return {};
        s.prepend(QStringLiteral("https://"));
    }
    const QUrl url(s, QUrl::TolerantMode);
    return isWebUrl(url) ? url : QUrl();
}

QUrl readLaterUrl(const QString& input) {
    // ":~:" after the # starts the browser's own directives, such as the text to highlight. They never name a page.
    const auto hash = input.indexOf('#');
    const auto directives = hash < 0 ? -1 : input.indexOf(QLatin1String(":~:"), hash);
    QUrl url = normalizeWebUrl(directives < 0 ? input : input.left(directives));
    const QString name = url.fragment(QUrl::FullyDecoded);
    const bool route = name.startsWith('!') || name.contains('/');
    if (!route || name == u"!" || name == u"/" || name == u"!/") url.setFragment({});
    return url;
}

QString withoutLoginOf(const QUrl& address, const QString& text) {
    // The browser writes some characters of a login in another way than QUrl, and no ":" before an empty password.
    const auto plain = [](const QString& login) {
        const QString text = QUrl::fromPercentEncoding(login.toUtf8());
        return text.endsWith(':') ? text.chopped(1) : text;
    };
    const QString login = plain(address.userInfo(QUrl::FullyEncoded));
    if (login.isEmpty()) return text;
    // A pattern finds nothing in a text with half a character, which a broken UTF-16 page can have.
    const QString html = text.isValidUtf16() ? text : QString::fromUtf8(text.toUtf8());
    static const QRegularExpression logins("https?://([^/?#@\"<>\\s]+@)", QRegularExpression::CaseInsensitiveOption);
    QString out;
    qsizetype from = 0;
    for (auto it = logins.globalMatch(html); it.hasNext();) {
        const auto match = it.next();
        if (plain(match.captured(1).chopped(1).replace("&amp;", "&")) != login) continue;
        out += QStringView(html).mid(from, match.capturedStart(1) - from);
        from = match.capturedEnd(1);
    }
    return out + QStringView(html).mid(from);
}

QUrl canonicalFeedUrl(QUrl url) {
    url.setFragment({});
    if (url.path().isEmpty() && isWebUrl(url)) url.setPath(QStringLiteral("/"));
    if ((url.scheme() == u"https" && url.port() == 443) || (url.scheme() == u"http" && url.port() == 80))
        url.setPort(-1);
    return url;
}

QString accountEndpoint(const QString& input, bool freshRss) {
    auto url = normalizeWebUrl(input);
    if (url.isEmpty() || url.hasQuery() || url.hasFragment() || !url.userInfo().isEmpty()) return {};
    url = canonicalFeedUrl(url).adjusted(QUrl::NormalizePathSegments);
    QString base = url.toString(QUrl::FullyEncoded);
    while (base.endsWith('/')) base.chop(1);
    const QString suffix = QStringLiteral("/api/greader.php");
    if (freshRss && base.endsWith(suffix, Qt::CaseInsensitive)) {
        base.chop(suffix.size());
        while (base.endsWith('/')) base.chop(1);
    }
    return base;
}

QUrl subscriptionUrl(const QString& input) {
    return canonicalFeedUrl(normalizeWebUrl(input));
}

QByteArray legacyRootHash(const QUrl& url) {
    if ((!url.path().isEmpty() && url.path() != u"/") || !isWebUrl(url)) return {};
    auto root = canonicalFeedUrl(url);
    root.setPath({});
    return QCryptographicHash::hash(root.toEncoded(), QCryptographicHash::Sha256);
}

QByteArray subscriptionHash(const QUrl& url) {
    if (url.isEmpty()) return {};
    return QCryptographicHash::hash(canonicalFeedUrl(url).toEncoded(), QCryptographicHash::Sha256);
}

}
