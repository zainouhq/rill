#pragma once
#include <QHash>
#include <QTimer>
#include "reader/OfflineImageCache.h"

// An image cache whose name lookups a test can answer. By default the fake server at 127.0.0.1 plays a
// public site, and every other name or address goes to the real lookup. The check of the answer is the app's.
class FakeLookupImageCache : public rill::OfflineImageCache {
public:
    using OfflineImageCache::OfflineImageCache;
    QHash<QString, QList<QHostAddress>> names{{"127.0.0.1", {QHostAddress("9.9.9.9")}}};
    QStringList lookedUp;
    bool holdLookups = false;             // answers wait in `held` until the test calls them
    QList<std::function<void()>> held;

protected:
    void lookUp(const QString& host, std::function<void(const QList<QHostAddress>&)> done) override {
        lookedUp << host;
        if (!names.contains(host)) return OfflineImageCache::lookUp(host, std::move(done));
        const auto answer = [done = std::move(done), addresses = names.value(host)] { done(addresses); };
        if (holdLookups) held << answer;
        else QTimer::singleShot(0, this, answer);
    }
};
