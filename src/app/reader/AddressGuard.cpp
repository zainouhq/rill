#include "AddressGuard.h"
#include "Url.h"
#include <QHostInfo>
#include <QtEndian>
#include <algorithm>

namespace rill {

bool AddressGuard::isPublic(const QHostAddress& address, const QList<QNetworkAddressEntry>& own) {
    static const auto subnet = [](const char* text) { return QHostAddress::parseSubnet(QString::fromLatin1(text)); };
    // Not on the internet either: carriers (and Tailscale), protocol assignments, test networks some VPNs use.
    static const QList inner{subnet("100.64.0.0/10"), subnet("192.0.0.0/24"), subnet("198.18.0.0/15")};
    static const auto translated = subnet("64:ff9b::/96"), global = subnet("2000::/3"), sixToFour = subnet("2002::/16"), teredo = subnet("2001::/32");
    bool v4 = false;
    QHostAddress a(address.toIPv4Address(&v4));                 // ::ffff:192.168.0.1 is 192.168.0.1
    if (!v4 && address.isInSubnet(translated)) {                // and so is 64:ff9b::192.168.0.1, behind a NAT64
        const auto bytes = address.toIPv6Address();
        a = QHostAddress(qFromBigEndian<quint32>(bytes.c + 12));
        v4 = true;
    }
    if (!v4) a = address;
    if (!a.isGlobal() || a.isPrivateUse() || a.isUniqueLocalUnicast()
        || std::any_of(inner.begin(), inner.end(), [&](const auto& net) { return a.isInSubnet(net); })) return false;
    // The two older ways to put an IPv4 address into an IPv6 one; no website needs them.
    if (!v4 && (!a.isInSubnet(global) || a.isInSubnet(sixToFour) || a.isInSubnet(teredo))) return false;
    // At home every device has a global IPv6 address, and its network is a /64 even where the entry says /128.
    return std::none_of(own.begin(), own.end(), [&](const QNetworkAddressEntry& entry) {
        if (entry.ip().protocol() != a.protocol() || entry.prefixLength() <= 0) return a == entry.ip();
        return a.isInSubnet(entry.ip(), v4 ? entry.prefixLength() : std::min(entry.prefixLength(), 64));
    });
}

void AddressGuard::lookUp(const QString& host, std::function<void(const QList<QHostAddress>&)> done) {
    QHostInfo::lookupHost(host, this, [done = std::move(done)](const QHostInfo& info) { done(info.addresses()); });
}

void AddressGuard::findReach(const QUrl& url, std::function<void(Reach)> done) {
    lookUp(url.host(), [done = std::move(done)](const QList<QHostAddress>& addresses) {
        if (addresses.isEmpty()) return done(Reach::Unknown);
        QList<QNetworkAddressEntry> own;
        for (const auto& interface : QNetworkInterface::allInterfaces()) own << interface.addressEntries();
        done(std::all_of(addresses.begin(), addresses.end(), [&](const QHostAddress& a) { return isPublic(a, own); }) ? Reach::Public : Reach::Local);
    });
}

bool AddressGuard::sameOrigin(const QUrl& a, const QUrl& b) {
    const auto port = [](const QUrl& url) { return url.port(url.scheme() == u"https" ? 443 : 80); };
    return a.scheme() == b.scheme() && a.host() == b.host() && port(a) == port(b);
}

bool AddressGuard::isSafeRedirect(const QUrl& from, const QUrl& to) {
    return isWebUrl(to) && (from.scheme() != "https" || to.scheme() == "https");
}

}
