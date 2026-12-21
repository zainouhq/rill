#pragma once
#include "store/Store.h"
#include <QSqlQuery>

namespace rill {
// Seed pre-existing rows without going through setup. Model and sync tests
// also use incomplete accounts and synthetic providers with no login.
struct AccountFixture {
    static qint64 insert(Store& store, const AccountRecord& account) {
        return store.insertAccount(account);
    }
    static bool changeEndpoint(Store& store, const AccountRecord& account) {
        QSqlQuery q(store.m_db);
        q.prepare("UPDATE accounts SET endpoint=? WHERE id=?");
        q.addBindValue(account.endpoint);
        q.addBindValue(account.id);
        return q.exec() && q.numRowsAffected() == 1;
    }
};
}
