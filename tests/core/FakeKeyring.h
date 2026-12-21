#pragma once
#include "sources/MinifluxKeyring.h"
#include <QHash>
#include <QMutex>
#include <atomic>

struct FakeKeyring : rill::MinifluxKeyring {
    QMutex mutex;
    QHash<QString, QByteArray> data;
    QHash<QString, QByteArray> values() { QMutexLocker lock(&mutex); return data; }
    std::atomic_int writes = 0, removals = 0;
    std::atomic_bool available = true;
    QByteArray read(const QString& slot) override { return available ? values().value(slot) : QByteArray{}; }
    bool write(const QString& slot, const QByteArray& key) override {
        ++writes;
        if (!available) return false;
        QMutexLocker lock(&mutex);
        data.insert(slot, key);
        return true;
    }
    bool remove(const QString& slot) override {
        if (!available) return false;
        QMutexLocker lock(&mutex);
        data.remove(slot);
        ++removals;
        return true;
    }
};
