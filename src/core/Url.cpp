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

QByteArray subscriptionHash(const QUrl& url) {
    return QCryptographicHash::hash(url.toEncoded(QUrl::RemoveFragment), QCryptographicHash::Sha256);
}

QUrl subscriptionUrl(const QString& input) {
    return normalizeWebUrl(input).adjusted(QUrl::RemoveFragment);
}

}
