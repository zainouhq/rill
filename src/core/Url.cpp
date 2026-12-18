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

QUrl canonicalFeedUrl(QUrl url) {
    url.setFragment({});
    if (url.path().isEmpty() && isWebUrl(url)) url.setPath(QStringLiteral("/"));
    if ((url.scheme() == u"https" && url.port() == 443) || (url.scheme() == u"http" && url.port() == 80))
        url.setPort(-1);
    return url;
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
