#pragma once
#include <QObject>
#include <functional>
#include "store/Store.h"
#include "sources/Source.h"

namespace rill {

class ActionQueue : public QObject {
    Q_OBJECT
public:
    explicit ActionQueue(Store& store, QObject* parent = nullptr);

    void record(qint64 accountId, qint64 articleId, const QString& action, qint64 now);
    void recordMarkAllRead(qint64 accountId, const QString& scope, qint64 cutoff, qint64 now);

    struct DrainResult { int pushed = 0; int failed = 0; QString stoppedOn; };
    void drain(Source& source, qint64 accountId, std::function<void(DrainResult)> done);

    static QString opposite(const QString& action);

private:
    void drainNext(Source& source, QList<PendingAction> remaining, DrainResult acc, std::function<void(DrainResult)> done);
    Store& m_store;
};

}
