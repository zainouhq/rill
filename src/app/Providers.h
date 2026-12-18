#pragma once
#include "sources/FreshRssSource.h"
#include "sources/LocalSource.h"
#include "sources/MinifluxSource.h"
#include "sync/SyncEngine.h"

inline QHash<QString, rill::SyncEngine::Provider> appProviders(rill::Store& store, QNetworkAccessManager& nam,
        std::shared_ptr<rill::MinifluxKeyring> keys = rill::MinifluxKeyring::platform()) {
    return {
        {"miniflux", {rill::MinifluxSource::providerCapabilities(), [keys, &store](const rill::AccountRecord& a, QObject* parent) {
            return new rill::MinifluxSource(store, a, keys, parent);
        }}},
        {"local", {rill::LocalSource::providerCapabilities(), [&nam](const rill::AccountRecord&, QObject* parent) {
            return new rill::LocalSource(&nam, parent);
        }}},
        {"freshrss", {rill::FreshRssSource::providerCapabilities(), [&nam, &store](const rill::AccountRecord& a, QObject* parent) {
            return new rill::FreshRssSource(&nam, a, store.feeds(a.id), store.folders(a.id), parent);
        }}}
    };
}
