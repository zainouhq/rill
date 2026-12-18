#pragma once
#include "sources/MinifluxKeyring.h"
#include <QHash>

struct FakeKeyring : rill::MinifluxKeyring {
    QHash<QString, QByteArray> values;
    bool available = true;
    QByteArray read(const QString& slot) override { return available ? values.value(slot) : QByteArray{}; }
    bool write(const QString& slot, const QByteArray& key) override {
        if (!available) return false;
        values.insert(slot, key);
        return true;
    }
    bool remove(const QString& slot) override {
        if (!available) return false;
        values.remove(slot);
        return true;
    }
};
