#pragma once
#include <QVariant>

namespace rill {

// QML numbers lose integer precision above 2^53. Carry larger SQLite
// keys as decimal strings and convert QVariant directly back to qint64.
inline QVariant itemKey(qint64 id) {
    return id > 9007199254740991LL ? QVariant(QString::number(id)) : QVariant(id);
}

}
