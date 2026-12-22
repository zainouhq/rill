#pragma once
#include "Source.h"

namespace rill {

// One run of subscriptions into one account, such as an OPML import. Its changes share one
// listing of the account instead of fetching all its subscriptions before and after every feed.
// A change trusts the server's own answer. The listing after the last one settles what became
// of each feed. Only a request whose reply was lost lists the account at once.
class SubscriptionBatch {
public:
    // Forgets the last run's listing, so a retry starts from the server's current state.
    void start();
    // The server's feeds: the last listing and the feeds and categories added since.
    const std::optional<SubscriptionSnapshot>& listing() const { return m_listing; }
    void setListing(SubscriptionSnapshot listing);
    // After a refusal or a request with an unknown outcome, the next change lists the account again.
    void dropListing() { m_listing.reset(); }
    // Whether the listing still covers these feeds, which Rill has stored. A refresh between two
    // changes may have found more.
    bool covers(const QSet<QString>& remoteIds) const;
    // Whether the feed is subscribed already, under any address on its way through redirects,
    // or is one this run added.
    bool lists(const SubscriptionChange& change) const;

    // The server confirmed this run's own request. remoteId is empty if it did not say which feed it made.
    void add(const SubscriptionChange& change, const QString& remoteId, const QString& folderRemoteId);
    bool added(const SubscriptionChange& change) const;
    // The reply to this request was lost. The feed may still appear, even after the listing that follows.
    void lost(const SubscriptionChange& change);
    void addCategory(const QString& remoteId, const QString& title);

    struct Outcome {
        enum class State { Missing, Existing, Added } state = State::Missing;
        std::optional<QString> elsewhere;   // the category holding it instead of the one asked for, empty for none
        QString title;                      // of the feed added, if known
    };
    // What became of each change this run sent, from a listing fetched after the last one.
    QList<Outcome> settle(const QList<SubscriptionChange>& sent, const SubscriptionSnapshot& now) const;
    // Categories created for this import, in any of its runs, that hold no feed.
    QStringList emptyCategories(const SubscriptionSnapshot& now) const;
    // Without such a listing: those the server confirmed no feed for.
    QStringList unfilledCategories() const;

private:
    // Where the addresses of several feeds lead. Two feeds may share a stop on the way, such as a
    // page that only sets a cookie, so a shared stop alone does not make them the same feed.
    struct Ways {
        QSet<QByteArray> asked, stops, ends;
        void insert(const SubscriptionChange& change);
        bool meet(const SubscriptionChange& change) const;
    };
    std::optional<SubscriptionSnapshot> m_listing;
    QSet<QByteArray> m_listed;                 // addresses in the last listing
    std::optional<QSet<QString>> m_before;     // feeds listed before the run added any
    QHash<QByteArray, QString> m_added;        // requested address -> remote ID
    Ways m_ways;                               // to the feeds added
    QSet<QByteArray> m_lost;                   // requested addresses
    QHash<QString, QString> m_categories;      // created ones: remote ID -> title, kept across retries
    QSet<QString> m_filled;                    // categories given a feed, kept likewise
};

}
