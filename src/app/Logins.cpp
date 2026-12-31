#include "Logins.h"
#include <QRegularExpression>
#include <QUrl>
#include "Url.h"

using namespace rill;

namespace {
// A pattern that also matches punctuation escaped once or more, as in an address inside another one's ?url=.
// <end> ends a host, and is what a login that can be cut out safely doesn't contain.
QRegularExpression pattern(QString text) {
    static const QList<std::pair<QString, QString>> names{
        // Parts of an address, then of a title.
        {"<login>", "(?!(?:acct|mailto)<colon>)(?:(?!<end>|<equals>|<colon>).)+<colon>(?:(?!<end>).)+<at>"},
        {"<start>", R"((?<![^\s()<>"'/?&=;,]))"},
        {"<user>", R"((?!(?:acct|mailto)<colon>)(?:(?!<colon>)[^\s/?#()<>"'])+)"},
        {"<port>", R"(\d{1,5}(?:<end>|$))"},
        {"<end>", "(?:[/?#&;,]|%(?:25)*(?:2F|3F|23|26|3B|2C))"},
        {"<colon>", "(?::|%(?:25)*3A)"},
        {"<slash>", "(?:/|%(?:25)*2F)"},
        {"<equals>", "(?:=|%(?:25)*3D)"},
        {"<at>", "(?:@|%(?:25)*40)"}};
    for (const auto& [name, value] : names) text.replace(name, value);
    return QRegularExpression(text, QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption
                                        | QRegularExpression::UseUnicodePropertiesOption);
}

// QRegularExpression reports no match on text too long for it, which here would let a login through. Longer
// addresses and titles are left out.
constexpr qsizetype kLongestText = 10'000;

// The start of an address: scheme, login and host. As in QUrl, a login ends at the last @ before the path. "feed:"
// may precede another scheme.
const QRegularExpression& addressStart() {
    static const auto re = pattern(R"(^(\s*(?:[a-z][a-z0-9+.-]*:)*//)([^/?#]*@)?(\[[^\]]*\]|[^/?#:]*))");
    return re;
}
}

std::optional<QString> addressWithoutLogin(QString address) {
    if (address.size() > kLongestText) return {};
    static const auto inner = pattern("(<colon><slash>{2})(?:(?!<end>).)+<at>");
    address.replace(addressStart(), "\\1\\3").replace(inner, "\\1");
    static const auto at = pattern("<at>");
    const auto url = normalizeWebUrl(address);
    if ((url.isEmpty() || !url.userInfo().isEmpty()) && address.contains(at)) return {};

    // The rest may hold another address. Where its host belongs, name:anything@ unless it is host.name:port.
    static const auto atHost = pattern(
        R"((?:<colon><slash>{1,2}|<slash>{2})(?!\[)(?!(?:localhost|(?:(?!<end>|<colon>).)+\.(?:(?!<end>|<colon>).)+)<colon><port>))"
        "(?:(?!<end>|<colon>).)+<colon>(?!<slash>{2}).*<at>");
    // Without a scheme: name:word@ as a path segment, or as a value if a path or port follows its host. A search
    // such as ?q=from:me@host.example has neither.
    static const auto bare = pattern(
        "(?:<slash><login>|(?:<end>|<equals>)<login>[\\w.-]+(?:<slash>|<colon>))");
    const auto rest = QStringView(address).mid(addressStart().match(address).capturedLength());
    for (const auto* re : {&atHost, &bare})
        if (const auto match = re->matchView(rest); match.hasMatch() || !match.isValid()) return {};   // invalid: it gave up
    return address;
}

QString titleWithoutLogin(QString title, const QStringList& addresses) {
    if (title.size() > kLongestText) return {};
    // Before the feed's own host: its own login, or any other whatever the password contains.
    for (const auto& address : addresses) {
        const auto start = addressStart().match(address);
        const auto login = start.captured(2), host = start.captured(3);
        if (host.isEmpty()) continue;
        if (!login.isEmpty())
            for (const auto& text : {login, QUrl::fromPercentEncoding(login.toUtf8())})
                title.replace(text + host, host, Qt::CaseInsensitive);
        title.remove(pattern(R"((?:(?<=//)[^\s:/]+:(?!\d{1,5}(?:[\s/?#]|$)).*|<start><user>:(?!\s|//)\S*)@(?=)"
                             + QRegularExpression::escape(host) + ")"));
    }
    static const auto address = pattern(R"([a-z][a-z0-9+.-]*<colon><slash>{2}\S*)");
    qsizetype from = 0;
    for (auto m = address.match(title); m.hasMatch(); m = address.match(title, from)) {
        const auto clean = addressWithoutLogin(m.captured()).value_or(QString());
        title.replace(m.capturedStart(), m.capturedLength(), clean);
        from = m.capturedStart() + clean.size();
    }
    // user:password@ before something like a host. "Podcast:Live@Home" is a name.
    static const auto bare = pattern(R"(<start><user><colon>[^\s/?#]+<at>(?=\[|localhost|[\w-]+(?:\.\w|:\d|/)))");
    title.remove(bare);
    return title.trimmed().isEmpty() ? QString() : title;
}
