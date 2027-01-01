#pragma once
#include <QHostAddress>
#include <QList>
#include <QNetworkInterface>
#include <QObject>
#include <QUrl>
#include <functional>

namespace rill {

// The address check for requests nobody here asked for (ReaderExtractor, OfflineImageCache, StoryThumbnail):
// whether a web address leads to the internet, or to this computer or its network. Otherwise whoever can write a link
// would make this computer send requests that only it can send.
class AddressGuard : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    // `own` are this computer's addresses: what shares a network with one of them is local, public or not.
    static bool isPublic(const QHostAddress& address, const QList<QNetworkAddressEntry>& own = {});
    // The same scheme, host and port: one server.
    static bool sameOrigin(const QUrl& a, const QUrl& b);

    enum class Reach { Public, Local, Unknown };   // Unknown: the name has no address
    // Where the URL's host leads. One local address among several makes it Local. Answers later, from the
    // event loop, and not once this object is gone.
    //
    // The request that follows looks the name up again and finds this answer in Qt's cache, except when it
    // expires in between: Qt cannot be told which address to ask.
    void findReach(const QUrl& url, std::function<void(Reach)> done);

protected:
    // A web address, and not from https to http. For replies with UserVerifiedRedirectPolicy, where Qt
    // leaves this to us as well.
    static bool isSafeRedirect(const QUrl& from, const QUrl& to);
    // Every address of a name; none when it has none. Later, from the event loop. A test answers itself.
    virtual void lookUp(const QString& host, std::function<void(const QList<QHostAddress>&)> done);
};

}
