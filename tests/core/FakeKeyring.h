#pragma once
#include "sources/MinifluxKeyring.h"
#include <QHash>
#include <QMutex>
#include <QThread>
#include <atomic>

struct FakeKeyring : rill::Keyring {
    QMutex mutex;
    QHash<QString, QByteArray> data;
    QHash<QString, QByteArray> values() { QMutexLocker lock(&mutex); return data; }
    std::atomic_int writes = 0, removals = 0;
    std::atomic_bool available = true;
    std::atomic_int delayMs = 0;             // of every read and write, as when the keyring's process is slow
    QByteArray read(const QString& slot) override { QThread::msleep(ulong(delayMs)); return available ? values().value(slot) : QByteArray{}; }
    bool write(const QString& slot, const QByteArray& key) override {
        ++writes;
        QThread::msleep(ulong(delayMs));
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
