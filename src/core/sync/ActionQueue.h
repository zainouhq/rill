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
    void recordMarkAllRead(qint64 accountId, const QString& scope, qint64 cutoff, qint64 now);

    // stoppedOn: the "auth:" or "network:" error that ended the drain early; the rest stays queued
    // with its attempts untouched. dropped: actions discarded up front for reaching the poison cap.
    struct DrainResult { int pushed = 0; int failed = 0; int dropped = 0; QString stoppedOn; };
    void drain(Source& source, qint64 accountId, std::function<void(DrainResult)> done);

    static QString opposite(const QString& action);
    static constexpr int kMaxAttempts = 10;

private:
    struct Drain;
    void drainNext(const std::shared_ptr<Drain>& d);
    Store& m_store;
    qint64 m_inFlight = 0;   // the action whose push is on the wire: record() can no longer cancel it
};

}
