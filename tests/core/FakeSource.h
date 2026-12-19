#pragma once
#include <QSet>
#include <QTimer>
#include "sources/Source.h"

class FakeSource : public rill::Source {
    Q_OBJECT
public:
    using rill::Source::Source;

    QList<rill::PendingAction> pushed;
    QList<rill::PendingAction>* pushedSink = nullptr;   // optional external copy that outlives this object
    QSet<QString> failActions;                  // action names whose push fails
    QString failureMessage = "push failed";     // error text returned for a failed push
    bool asyncCompletion = false;                // when set, pushAction's `done` fires on a later event-loop turn
    rill::ItemBatch batch;
    QString itemsError;
    rill::SubscriptionSnapshot subs;            // if feeds empty, echoes `current`
    rill::StateSnapshot state;                  // returned by fetchStateIds
    QString stateError;                         // when set, fetchStateIds fails with it
    std::function<void()> onFetchItems;         // invoked at the start of fetchItems when set
    std::function<void(const rill::PendingAction&)> onPush;   // invoked at the start of pushAction, while it is in flight
    int fetchItemsCalls = 0;
    int subsCalls = 0;
    bool current = true;                         // isCurrent(): false once an account change supersedes the job
    bool isCurrent() const override { return current; }

    void fetchSubscriptions(const QList<rill::FeedRecord>& current,
                            rill::Callback<rill::SubscriptionSnapshot> done) override {
        ++subsCalls;
        if (subs.feeds.isEmpty()) { rill::SubscriptionSnapshot s; s.feeds = current; done(rill::Result<rill::SubscriptionSnapshot>::success(s)); }
        else done(rill::Result<rill::SubscriptionSnapshot>::success(subs));
    }
    void fetchItems(const QList<rill::FeedRecord>&, const rill::SyncCursor&, rill::Callback<rill::ItemBatch> done) override {
        ++fetchItemsCalls;
        if (onFetchItems) onFetchItems();
        if (!itemsError.isEmpty()) done(rill::Result<rill::ItemBatch>::failure(itemsError));
        else done(rill::Result<rill::ItemBatch>::success(batch));
    }
    void fetchStateIds(rill::Callback<rill::StateSnapshot> done) override {
        if (!stateError.isEmpty()) done(rill::Result<rill::StateSnapshot>::failure(stateError));
        else done(rill::Result<rill::StateSnapshot>::success(state));
    }
    void pushAction(const rill::PendingAction& a, const std::optional<rill::ArticleRecord>&, rill::Callback<rill::Unit> done) override {
        if (onPush) onPush(a);
        if (failActions.contains(a.action)) { done(rill::Result<rill::Unit>::failure(failureMessage)); return; }
        pushed.append(a);
        if (pushedSink) pushedSink->append(a);
        if (asyncCompletion) {
            QTimer::singleShot(0, this, [done] { done(rill::Result<rill::Unit>::success(rill::Unit{})); });
        } else {
            done(rill::Result<rill::Unit>::success(rill::Unit{}));
        }
    }
    rill::SourceCapabilities caps{.syncRead = true, .syncStar = true, .markAllRead = true, .accountWideArticleIds = true};
    rill::SourceCapabilities capabilities() const override { return caps; }
    std::function<void(const rill::SubscriptionChange&, rill::Callback<rill::Unit>)> onChange;
    void applySubscriptionChange(const rill::SubscriptionChange& change, rill::Callback<rill::Unit> done) override {
        if (onChange) onChange(change, std::move(done));
        else Source::applySubscriptionChange(change, std::move(done));
    }
};
