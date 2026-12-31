#pragma once
#include <QStringList>
#include <optional>

// A remote feed's address or title may carry the login its server uses to fetch the feed. These leave that
// out by cutting text: QUrl would also rewrite the escapes, and returns nothing for an address it can't parse.

// The address without user:password@, nor one in an address it contains. Nothing if something that may be a login
// remains, such as one whose password has a separator in it: where it ends is then a guess.
std::optional<QString> addressWithoutLogin(QString address);

// A title may be the feed's address, contain one, or have it without the scheme. `addresses`: its own, to recognize
// their login and host in it.
QString titleWithoutLogin(QString title, const QStringList& addresses = {});
