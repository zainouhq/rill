#pragma once
#include <QObject>
#include <functional>
#include <memory>
#include "store/Store.h"
#include "sources/Source.h"

namespace rill {

class ActionQueue : public QObject {
    Q_OBJECT
public:
    explicit ActionQueue(Store& store, QObject* parent = nullptr);

    void record(qint64 accountId, qint64 articleId, const QString& action, qint64 now);
    bool recordReads(qint64 accountId, const QList<qint64>& ids, qint64 now, bool read = true);
    bool undoReads(qint64 accountId, const UndoReadResult& changes, qint64 streamId, qint64 now);
    qint64 recordMarkAllRead(qint64 accountId, const QString& scope, qint64 cutoff, qint64 now);

    // stoppedOn: an auth, network or storage error ended the drain early. The rest stays queued
    // with its attempts untouched. dropped: actions discarded for repeated failures or invalid ownership.
    struct DrainResult { int pushed = 0; int failed = 0; int dropped = 0; QString stoppedOn; };
    void drain(Source& source, qint64 accountId, std::function<void(DrainResult)> done);

    static QString opposite(const QString& action);
    static constexpr int kMaxAttempts = 10;

private:
    struct Drain;
    std::weak_ptr<Drain> m_activeDrain;
    void drainNext(const std::shared_ptr<Drain>& d);
    bool recordRejection(const PendingAction& rejected);
    void checkDelivery(qint64 accountId);
    bool mayHaveReachedServer(const PendingAction& action) const;
    Store& m_store;
    const qint64 m_recoveredThrough;
    QHash<qint64, qint64> m_uncertainThrough; // account -> last action with an ambiguous outcome
    QList<qint64> m_inFlight;   // record() cannot cancel actions already on the wire
};

}
