#pragma once
#include <QString>
#include <QUrl>

namespace rill {

// True for an absolute http(s) URL with a host: the only kind of link Rill fetches, follows or
// hands to the browser. Feed content is untrusted, so file:, javascript: and custom schemes are
// refused everywhere a URL from a feed or a launcher could otherwise reach the network stack or
// xdg-open.
bool isWebUrl(const QUrl& url);

// Normalises a user- or launcher-supplied address: trims it, maps the feed:// and feed:<url>
// pseudo-schemes, and prepends https:// when no scheme is given. Returns an empty QUrl unless
// the result is a web URL (see isWebUrl).
QUrl normalizeWebUrl(const QString& input);

// A fragment selects a position in a document, not a separate subscription.
QUrl subscriptionUrl(const QString& input);
// Compare redirect destinations without retaining temporary signed URLs.
QByteArray subscriptionHash(const QUrl& url);

}
