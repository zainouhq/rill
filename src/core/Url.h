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

// The link a save stores in Read Later, which finds saved items by their exact link: normalizeWebUrl()
// without the #section, so that one page is one item. A fragment that starts with "!" or contains "/"
// stays: sites that load pages by script name them there (#!/post/1, #/post/1, #inbox/1). A marker alone
// (#!, #/) names none. Links already stored keep theirs, and saving one of them as it is finds it. A login
// stays, to ask for the page with; Store::saveReadLater() stores the link without it. Every save goes through
// this, in AppController::saveReadLater() and Store::saveForRule().
QUrl readLaterUrl(const QString& input);
// `html` without the login of `address` in its links. The reader resolves a page's relative links against the
// address it fetched, so they repeat that login. Any other login is the page's own text and stays.
QString withoutLoginOf(const QUrl& address, const QString& html);
QString accountEndpoint(const QString& input, bool freshRss);

// Normalize root paths, fragments and default ports for old rows, discovery and OPML.
QUrl canonicalFeedUrl(QUrl url);
QUrl subscriptionUrl(const QString& input);

// A redirect target may contain a temporary access token. Persist only its digest.
QByteArray subscriptionHash(const QUrl& url);
// Earlier releases also hashed the empty HTTP root path. Only root URLs have a legacy key.
QByteArray legacyRootHash(const QUrl& url);

}
