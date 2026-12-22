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
