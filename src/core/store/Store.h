#pragma once
#include <QObject>
#include <QSet>
#include <QSqlDatabase>
#include <QHash>
#include <compare>
#include <map>
#include <functional>
#include <optional>
#include "Types.h"
#include "SearchQuery.h"
#include "parse/ContentFilter.h"
#include "sync/ReadLaterMerge.h"
#include <memory>

namespace rill {

struct ArticleCursor {
    qint64 publishedAt, id;
    auto operator<=>(const ArticleCursor&) const = default;
};

struct ArticlePage {
    static constexpr int size = 200;
    QList<ArticleRecord> rows;
    std::optional<ArticleCursor> next;
    bool ok = true;
};

// Changes accepted by the UI while the import owns the writer.
struct ArticleFlagPreviews {
    QHash<qint64, bool> read, star;
    QHash<qint64, qint64> unreadChanges;
};

struct UnreadCounts {
    QHash<qint64, int> perFeed;
    QHash<qint64, int> perFolder;
    QHash<qint64, int> perAccount;
    int total = 0;
    int readLater = 0;    // unread in the readlater account
    // Starred articles, read or not: what the Starred mode lists and badges.
    QHash<qint64, int> starredPerFeed;
    QHash<qint64, int> starredPerFolder;
    QHash<qint64, int> starredPerAccount;
    int starred = 0;
    int readLaterStarred = 0;
    // Within the day passed to unreadCounts(): unread, and starred read or not.
    int today = 0, todayStarred = 0;
    QHash<qint64, int> todayPerAccount, todayStarredPerAccount;
    // Read Later tags: unread, and starred read or not. Each saved article counts once per tag.
    QHash<qint64, int> perTag, starredPerTag;
};

// One account, in display order within each parent. Key 0 holds the roots.
struct SubscriptionTree {
    QHash<qint64, QList<FolderRecord>> folders;
    QHash<qint64, QList<FeedRecord>> feeds;
};

struct SubscriptionKey {
    ViewKind kind;
    qint64 id;
    bool operator==(const SubscriptionKey&) const = default;
};

struct SubscriptionMove {
    qint64 accountId;
    SubscriptionKey item;
    qint64 parentId; // 0 is the account root
    std::optional<SubscriptionKey> anchor; // append when absent
    bool after = false;
};

struct OpmlDocument;
struct OpmlImportResult { int imported = 0, folders = 0, skipped = 0; };

struct UpsertResult { int inserted = 0; int updated = 0; bool ok = false; };
// What acting rules did: the articles they changed, for the caller to queue for the server, how many links
// are new in Read Later, and the articles to announce once all of it is committed.
struct RuleNotice {
    qint64 article = 0;
    bool read = false;      // marked read by a rule that also announces it, so that is no reason to leave it out
    bool operator==(const RuleNotice&) const = default;
};
struct RuleActions { QList<qint64> read, starred; int saved = 0; QList<RuleNotice> notify; };
struct RemoteStateResult { int readChanged = 0; int starChanged = 0; bool ok = false; };
struct MarkAllReadResult {
    int changed = 0;
    QHash<qint64, qint64> unreadRevisions;
    QHash<qint64, QList<qint64>> idsByAccount;   // account id -> article ids this call marked read
};

struct FilterSaveResult {
    qint64 id = 0;
    QString error;     // empty on success
};

// What a rule matches now. Read Later is left out, and for a rule that hides so are starred articles.
struct FilterPreview {
    int count = 0, unread = 0;
    QStringList titles;    // newest first
    QString error;
};

// The tag a change made, found or renamed, or why it was refused. A label that names another tag
// is refused with that tag in conflictId and conflictLabel: mergeTags() joins them.
struct TagChange {
    qint64 id = 0;
    QString error;
    qint64 conflictId = 0;
    QString conflictLabel;
    bool ok() const { return error.isEmpty(); }
};

// Read Later sync (RILL-57). What applying a segment or a snapshot did, or why it applied nothing.
struct ReadLaterApply {
    bool ok = false;
    int applied = 0;                    // ops newly applied, or links a snapshot changed
    readlater::Refusal refusal = readlater::Refusal::None;
    QString error;
};
// The next journal segment or a snapshot to publish, with the name it goes under.
struct ReadLaterOutgoing {
    qint64 first = 0, last = 0;         // a segment's ops; a snapshot's last own op in `last`
    QString name;
    QByteArray data;                    // empty when there is nothing to publish
};
struct ReadLaterSyncState {
    QString device;
    qint64 seq = 0, published = 0;
    readlater::Clock clock;
    readlater::Context context;
    // Its files on the storage (RILL-58; the columns are described with schema version 9).
    QString installation, snapshot, pendingSnapshot, headEtag;
    bool headDirty = false, headWritten = false, snapshotDue = false;
    // From the other devices: the snapshot joined last and the ETag of the head applied in full.
    QHash<QString, QString> joined, heads;
};
// The WebDAV location Read Later syncs with. The password is in the system keyring; secretRef is part
// of its slot there.
struct ReadLaterLocation {
    QString endpoint, username, secretRef;
    qint64 connectedAt = 0, lastSuccess = 0;        // seconds; 0 for never
    bool operator==(const ReadLaterLocation&) const = default;
};

struct UndoReadResult {
    QList<qint64> restored, keptRead;
    QSet<qint64> keptUnread;
};

class Store : public QObject {
    Q_OBJECT
public:
    explicit Store(QObject* parent = nullptr);
    ~Store() override;

    // Why the last open() failed. Unreadable covers damage, permissions and locks alike.
    enum class OpenError { None, Unreadable, Incompatible, Newer };
    bool open(const QString& path, QString* error = nullptr);
    OpenError openError() const { return m_openError; }
    // One read-only snapshot of an existing library at schema::kOldestReadable or later. No migrations.
    bool openSnapshot(const QString& path, QString* error = nullptr);
    // Remove an empty WAL log and shared memory left by read-only connections
    // when no other connection has the library open.
    static void removeIdleWal(const QString& path);
    std::optional<qint64> unreadTotal(qint64 accountId = 0, bool includeHidden = false) const;
    bool isOpen() const;
    QString databasePath() const { return m_db.databaseName(); }
    // Changes only for commits by another connection. Compare on the same Store.
    std::optional<qint64> dataVersion() const;
    // Stage results inside the callback. A concurrent commit can cause a retry.
    std::optional<qint64> readConsistently(const std::function<bool(qint64)>& read) const;
    bool retainRead(QSet<qint64>& ids) const;
    int schemaVersion() const;
    bool outdated() const;      // an openSnapshot() library that this version would upgrade on opening it

    // accounts
    // Zero means no match. A failed insert reports the winning row on conflict.
    qint64 matchingAccount(const AccountRecord& a) const;
    qint64 addAccount(const AccountRecord& a, qint64* duplicate = nullptr);
    QList<AccountRecord> accounts() const;
    std::optional<AccountRecord> account(qint64 id) const;
    std::optional<AccountRecord> accountByKind(const QString& kind) const;
    void updateAccount(const AccountRecord& a);
    bool removeAccount(qint64 id, const std::optional<QString>& expectedToken = {});
    bool replaceCredential(const AccountRecord& previous, const QString& reference);
    bool setAccountSyncResult(qint64 id, std::optional<qint64> lastSyncAt, const QString& error);
    void setAccountAuthToken(qint64 id, const QString& token);
    bool setAccountMarkReadOnScroll(qint64 id, bool on);

    // folders
    qint64 upsertFolder(const FolderRecord& f);
    std::optional<OpmlImportResult> importOpml(qint64 accountId, const OpmlDocument& doc);
    std::optional<FolderRecord> folder(qint64 id) const;
    bool moveFolder(qint64 id, std::optional<qint64> parentId, const QString& newTitle = {});
    // A server renamed the folder's stream. Keep the row, and with it selection and collapse state.
    bool setFolderRemoteId(qint64 id, const QString& remoteId);
    QSet<qint64> folderFeedIds(qint64 folderId, bool* ok = nullptr) const;  // includes subfolders
    // `ok` tells a failed or incomplete read from an account with no rows.
    QList<FolderRecord> folders(qint64 accountId, bool* ok = nullptr) const;
    SubscriptionTree subscriptions(qint64 accountId, bool* ok = nullptr) const;
    bool canReparent(const SubscriptionMove& move) const;
    bool reorderSubscription(const SubscriptionMove& move);
    bool removeFolder(qint64 id);

    // feeds
    qint64 upsertFeed(const FeedRecord& f);
    int subscriptionCount(qint64 accountId) const;
    QList<FeedRecord> feeds(std::optional<qint64> accountId = std::nullopt, bool* ok = nullptr) const;
    std::optional<QList<FeedRecord>> feedSummaries(qint64 accountId) const;
    std::optional<QList<FolderRecord>> folderSummaries(qint64 accountId) const;
    std::optional<QList<AccountRecord>> accountSummaries(qint64 accountId) const;
    std::optional<FeedRecord> feed(qint64 id) const;
    bool updateFeed(const FeedRecord& f);
    bool editFeedDetails(const FeedRecord& f, bool move);
    bool setFeedReadingMode(qint64 id, ReadingMode mode);
    bool setFeedIcon(const FeedRecord& feed, const QString& path);
    bool subscribed(qint64 accountId, const QUrl& url, qint64 exceptId = 0, const QByteArray& resolved = {},
                    const QByteArray& legacyResolved = {}) const;
    // The feed subscribed() finds: requested or resolved address, including a redirect target the server kept.
    std::optional<qint64> subscribedFeed(qint64 accountId, const QUrl& url, qint64 exceptId = 0, const QByteArray& resolved = {},
                                         const QByteArray& legacyResolved = {}) const;
    // Persist the validated response and its cache headers as one unit. Zero id creates a feed. `notices` receives
    // the new articles which rules of this device want announced.
    bool saveValidatedFeed(const FeedRecord& f, const QList<ParsedItem>& items, qint64 fetchedAt, bool move = false,
                           const QByteArray& legacyResolved = {}, QList<RuleNotice>* notices = nullptr);
    void updateFeedState(const FeedRecord& f);
    bool removeFeed(qint64 id);
    struct FeedCounts { int articles = 0, starred = 0; QByteArray fingerprint; };
    std::optional<FeedCounts> feedCounts(qint64 id) const;

    // List models need only metadata. Full records remain the default for other callers.
    enum class Fields { Full, List };
    UpsertResult upsertArticles(qint64 feedId, const QList<ParsedItem>& items, qint64 fetchedAt, bool complete = true);
    // A nonzero account also enforces account-wide remote ID uniqueness during sync.
    qint64 insertRemoteArticle(const ArticleRecord& a, qint64 uniqueInAccount = 0, bool preserveMissingUrl = false);
    QList<ArticleRecord> articles(const ViewSelector& view, int limit = 500, int offset = 0, Fields fields = Fields::Full,
                                  const QSet<qint64>& hidden = {}) const;
    // Resolve once per result set. Reuse for paging and actions until the next refresh.
    SearchQuery resolveSearch(const ViewSelector& view, const SearchQuery& query,
                              const QSet<qint64>& hidden = {}, const QSet<qint64>& sticky = {}) const;
    // Metadata only. A blank query lists the view. Sticky IDs bypass only its read/star filter.
    ArticlePage articlePage(const ViewSelector& view, const SearchQuery& query = {},
                            std::optional<ArticleCursor> after = {}, const QSet<qint64>& hidden = {},
                            const QSet<qint64>& sticky = {}, int limit = ArticlePage::size) const;
    // The nearest newer rows in display order. next is the first omitted key above them.
    ArticlePage newerArticles(const ViewSelector& view, const SearchQuery& query, ArticleCursor before,
                              const QSet<qint64>& hidden, const QSet<qint64>& sticky, int limit = ArticlePage::size) const;
    std::optional<ArticleRecord> nextUnreadAfter(const ViewSelector& view, const SearchQuery& query, ArticleCursor after,
                                                 const QSet<qint64>& hidden, const QSet<qint64>& sticky,
                                                 const QList<qint64>& alsoUnread = {}) const;
    std::optional<ArticleRecord> article(qint64 id) const;
    std::optional<ArticleRecord> articleByRemoteId(qint64 accountId, const QString& remoteId,
                                                    std::optional<qint64> feedId = std::nullopt) const;
    QList<ArticleRecord> articlesByIds(const QList<qint64>& ids, Fields fields = Fields::Full) const;   // the existing articles among `ids`, in no order
    void setRead(qint64 articleId, bool read);
    void setStarred(qint64 articleId, bool starred);
    bool setReaderHtml(qint64 articleId, const QString& url, const QString& html);
    QHash<qint64, qint64> unreadSnapshot(const ViewSelector& view, qint64 cutoffFetchedAt,
                                        const SearchQuery& query = {},
                                        const QSet<qint64>& excludedAccounts = {},
                                        const ArticleFlagPreviews& previews = {}, bool* ok = nullptr) const;
    // unreadSnapshot() in one pass, split around an article in list order (published_at, then id, both
    // descending): the rows before it (newer) and after it (older). The article itself is in neither.
    struct UnreadSplit { QHash<qint64, qint64> newer, older; };
    std::optional<UnreadSplit> unreadAround(const ViewSelector& view, qint64 cutoffFetchedAt, ArticleCursor pivot,
                                            const SearchQuery& query = {}, const QSet<qint64>& excludedAccounts = {},
                                            const ArticleFlagPreviews& previews = {}) const;
    // Rows a rule hides stay unread unless includeHidden says they were shown.
    MarkAllReadResult markReadByIds(const QList<qint64>& ids, const QHash<qint64, qint64>& revisions = {},
                                    const QSet<qint64>& excludedAccounts = {}, bool includeHidden = false);
    std::optional<UndoReadResult> undoMarkRead(qint64 accountId, const QList<qint64>& ids,
                                                const QHash<qint64, qint64>& revisions);
    // Marks every unread article in `view` that arrived (fetched_at) at or before `cutoffFetchedAt`.
    // Arrival time, not published_at, so a future-dated item can still be cleared and the local
    // cut matches FreshRSS, whose mark-all-as-read `ts` compares crawl time.
    MarkAllReadResult markAllRead(const ViewSelector& view, qint64 cutoffFetchedAt, const QSet<qint64>& excludedAccounts = {});
    // Read Later, store-first: saveReadLater() writes (or revives as unread, dated `now`) a
    // link-only row for `url` before any network fetch and returns its id; once extraction
    // succeeds, setReadLaterContent() fills in the page. A failed extraction never downgrades
    // content that an earlier save already stored. A row stored as `exact`, the address as given, is
    // revived before one for `url`, and keeps its link: earlier versions stored a page's #section.
    // A login in `url` is not stored, because the link syncs. Given `exact`, a row that an earlier version
    // stored with a login is revived too, whatever login the address has now, and keeps its link.
    // `title` does not replace the one a rule saved the link with.
    qint64 saveReadLater(qint64 feedId, const QString& url, qint64 now, const QString& exact = {});
    void setReadLaterContent(qint64 articleId, const QString& title, const QString& author, const QString& html);
    // Read Later pages with their stored copies, most recently saved first, one at a time: `visit`
    // returns false to stop. readerHtml is empty when it is the same text as contentHtml. False when
    // the lookup fails at any point, so a caller never mistakes an error for a short library.
    struct SavedPage { qint64 id = 0, accountId = 0; QString url, contentHtml, readerHtml; };
    bool savedPages(const std::function<bool(const SavedPage&)>& visit, std::optional<qint64> articleId = {}) const;
    // At most `limit` pages with an ID above `afterId`, in ID order: a walk in steps that a save
    // meanwhile cannot make skip a page.
    bool savedPagesAfter(qint64 afterId, int limit, const std::function<bool(const SavedPage&)>& visit) const;

    // Read Later items and tags. A saved article keeps its id for good, and with it its uid and tags:
    // saving the link again revives the same row. Tags belong to saved articles only. Each change is
    // one transaction and emits tagsChanged and, when it changes which articles a tag lists,
    // articlesChanged.
    static constexpr int kMaxTagLength = 64;     // characters (code points) of the label
    // The label as stored: Unicode composed, control and invisible format characters dropped (zero-width
    // joiners and a flag's tag characters stay), whitespace trimmed and collapsed. Empty for no label.
    static QString tagLabel(const QString& text);
    // What makes two labels one tag: the label folded for case and compatibility forms, without
    // zero-width joiners. Empty for no label.
    static QString tagKey(const QString& text);
    std::optional<bool> hasSavedItems() const;
    // The saved article's library-independent id; empty for an article that is not a saved one.
    std::optional<QString> savedItemUid(qint64 articleId) const;
    // Every tag by label, with how many saved articles carry it.
    std::optional<QList<TagRecord>> tags() const;
    std::optional<QList<TagRecord>> articleTags(qint64 articleId) const;
    // The tag with this label's key, created if there is none.
    TagChange createTag(const QString& label);
    // Adds the tag with this label's key, created if needed, to a saved article. Adding it twice is a no-op.
    TagChange tagArticle(qint64 articleId, const QString& label);
    bool untagArticle(qint64 articleId, qint64 tagId);
    // Another spelling of the same key relabels the tag; another tag's key is a conflict, never a merge.
    TagChange renameTag(qint64 id, const QString& label);
    // Moves from's articles to into, once each, and deletes from. No article is deleted.
    bool mergeTags(qint64 from, qint64 into);
    // Deletes the tag and its links. No article is deleted.
    bool removeTag(qint64 id);

    // Highlights on saved articles, by start offset. Each change is one transaction and emits
    // highlightsChanged(articleId); moving anchors does not, as it changes nothing shown.
    static constexpr int kMaxHighlightLength = 20000;   // UTF-16 code units of the quote
    static constexpr int kMaxNoteLength = 10000;        // UTF-16 code units of a note
    std::optional<QList<HighlightRecord>> highlights(qint64 articleId) const;
    std::optional<HighlightRecord> highlight(qint64 id) const;
    // Stores a new highlight (its id, uid and dates are assigned) on a saved article. 0 when the
    // article is not a saved one or the write failed.
    qint64 addHighlight(const HighlightRecord& highlight, qint64 now);
    // With `shown`, the note the person was looking at: refused, with `changed` set, when the stored
    // note is another by now (sync applied one meanwhile), so no text is replaced or removed unseen.
    bool setHighlightNote(qint64 id, const QString& note, qint64 now, const std::optional<QString>& shown = {},
                          bool* changed = nullptr);
    bool removeHighlight(qint64 id, const std::optional<QString>& shown = {}, bool* changed = nullptr);
    // Writes where each highlight was placed again (offsets, context and text hash), for the rows
    // whose quote is still the one given. One transaction.
    bool moveHighlights(const QList<HighlightRecord>& moved);
    // Removes a saved article with its tags and highlights. With sync on, the deletion travels as a
    // tombstone; saving the link again revives it. False when the article is not a saved one.
    // With `shown` (what savedItemNotes() gave) nothing is removed once its highlights or notes are
    // others by now; `changed` then says so.
    bool removeSavedItem(qint64 articleId, const std::optional<QString>& shown = {}, bool* changed = nullptr);
    // A digest of the article's highlights and notes; nullopt when they cannot be read.
    std::optional<QString> savedItemNotes(qint64 articleId) const;

    // Read Later sync, transport-independent (RILL-57; docs/superpowers/specs/read-later-sync.md).
    // Off until enableReadLaterSync(). While on, every change to a saved article, its tags or its
    // highlights becomes ops in an outbound journal, in the transaction that made it (writes by
    // another connection, at its commit; a write outside any transaction, at the next one). Remote
    // segments and snapshots are checked whole before anything is applied, then applied, merged and
    // written to the Read Later tables in one transaction: a failure leaves the library as it was.
    // Applying the same segment again changes nothing. Article bodies never enter the journal.
    //
    // Turns sync on under `deviceId` and journals the existing library as ordinary ops. Enabling
    // again with the same id does nothing; another id is refused while one is set.
    bool enableReadLaterSync(const QString& deviceId);
    std::optional<ReadLaterSyncState> readLaterSyncState() const;    // nullopt when off or on failure
    // Turns pending local changes into ops now (also done at every commit).
    bool journalReadLater();
    // The oldest unpublished ops, at most maxOps, as one segment; data is empty when all are
    // published. The same ops give the same bytes, so a retry writes the same file.
    std::optional<ReadLaterOutgoing> readLaterOutgoing(int maxOps = readlater::kSegmentMaxOps);
    // The ops up to `last` reached the storage: they leave the outbox.
    bool markReadLaterPublished(qint64 last);
    // A refusal of Unreadable, Ahead or Gap is "not yet": the same file may apply later (Unreadable
    // also when it touches a link whose stored sync state this version cannot read). Not ok with no
    // refusal is a failed write.
    // Another device's segment. Refused whole if it does not parse, fails its checksum, names
    // another device, is of a newer format version, holds an op this version cannot apply, is dated
    // over a day ahead, or starts past the next op expected from that device.
    ReadLaterApply applyReadLaterSegment(const QString& device, const QByteArray& data);
    // Another device's compacted library, joined into this one. Joining it again changes nothing.
    ReadLaterApply joinReadLaterSnapshot(const QString& device, const QString& name, const QByteArray& data);
    // Compaction, in the order the design gives: prepare records the snapshot's name before its upload
    // and changes nothing else; adopt joins the uploaded snapshot into this library, which drops
    // what it dropped (tombstones past the retention, with what their deletes saw), and announces it.
    // One whose upload never landed is forgotten. Refused (nullopt) while the outbox holds
    // unpublished ops. A snapshot over maxBytes comes back without data and is not recorded: readers
    // refuse files that large.
    std::optional<ReadLaterOutgoing> prepareReadLaterSnapshot(qint64 maxBytes, qint64 retentionMs = readlater::kRetentionMs);
    ReadLaterApply adoptReadLaterSnapshot(const QString& name, const QByteArray& data);
    bool forgetReadLaterSnapshot();
    // The merged library: saved items with every uid, deleted items with the notes their delete never
    // saw, recovered notes and conflicting note copies.
    std::optional<readlater::LibraryView> readLaterSyncView() const;
    // Everything a person has in Read Later, for an export: readLaterSyncView() where sync has ever been
    // on, with what the tables hold over it (a link sync cannot carry, a change not journaled yet), and
    // the tables alone where it has not. Reads only, so an openSnapshot() library will do.
    struct ReadLaterExport {
        readlater::LibraryView view;
        int unreadable = 0;     // links whose stored sync state cannot be read: their recovered notes and
                                // conflicting copies are missing from the view
    };
    std::optional<ReadLaterExport> readLaterExport() const;
    // The most recently saved page that a rule saved or that came from another device and has no text yet, among those
    // `eligible` accepts. With an article ID, that page alone. False when the library cannot be read.
    struct ArrivedPage { qint64 id = 0; QString uid, url, title; bool byRule = false; };
    bool readLaterArrivedPage(std::optional<ArrivedPage>& out, const std::function<bool(const ArrivedPage&)>& eligible,
                              std::optional<qint64> articleId = {}) const;
    // Dismisses a note readLaterSyncView() lists apart from any saved item (with a deleted item, or
    // recovered) on every device. False when no such note is listed, or when `shown` says that it is not
    // what the person has seen: another device may have changed it meanwhile.
    bool dismissReadLaterNote(const QString& url, const QString& highlightId,
                              const std::function<bool(const readlater::HighlightView&)>& shown = {});

    // What the device protocol keeps between requests (sync/ReadLaterDevice). Every apply, join, adopt
    // and publish above marks the head as needing a write in the same transaction.
    std::optional<QList<QJsonObject>> readLaterOutbox() const;      // every unpublished op, in order
    std::optional<qint64> readLaterUnsent() const;                  // how many there are
    bool setReadLaterHeadWritten(const QString& etag);
    bool setReadLaterHeadSeen(const QString& device, const QString& etag);       // an empty ETag forgets it
    // The location no longer holds this device's files: they are replaced by a snapshot at the next chance.
    bool markReadLaterFilesLost();
    // Another installation uses this library's device id, or this library is a copy of one that does:
    // from here on it is `deviceId`, and its unpublished ops go out again under that id. Nothing it
    // shows changes; the old id becomes another device whose files are read like any other's.
    bool replaceReadLaterDevice(const QString& deviceId, const QString& installation);
    bool setReadLaterInstallation(const QString& installation);

    // The connection. Connecting turns the journal on (under `deviceId`, unless the library already has
    // an id) and forgets what was known of an earlier location's files; disconnecting removes only the
    // location, so everything saved, every unsent op and every recovered note stays.
    std::optional<ReadLaterLocation> readLaterLocation() const;     // nullopt when not connected or on failure
    bool connectReadLater(const ReadLaterLocation& location, const QString& deviceId, const QString& installation);
    bool disconnectReadLater();
    bool setReadLaterSynced(qint64 at);
    std::optional<QSet<QString>> readLaterLinks() const;            // every saved link
    // For tests: the clock the journal stamps ops with, in milliseconds. Returns the previous one.
    std::function<qint64()> setReadLaterClock(std::function<qint64()> clock);

    QSet<QString> remoteIdsForAccount(qint64 accountId) const;
    RemoteStateResult applyRemoteState(qint64 accountId, const QSet<QString>& unreadRemoteIds, const QSet<QString>& starredRemoteIds,
                                       const std::optional<QHash<QString, RemoteStateIds>>& byFeed = {});
    // Pass ok to distinguish a failed lookup from a successful empty result.
    int unreadCount(const ViewSelector& view, const SearchQuery& query = {},
                    const QSet<qint64>& excludedAccounts = {}, bool* ok = nullptr) const;
    // Whether unreadCount() is more than zero, without counting. False on failure too.
    bool hasUnread(const ViewSelector& view, const SearchQuery& query = {}, const QSet<qint64>& excludedAccounts = {}) const;
    QList<qint64> unreadAccountIds(const ViewSelector& view, const SearchQuery& query = {}, bool* ok = nullptr) const;
    QList<ArticleRecord> search(const ViewSelector& view, const SearchQuery& query, int limit = 200, Fields fields = Fields::Full,
                                int offset = 0, const QSet<qint64>& hidden = {}, bool* ok = nullptr) const;
    QList<ArticleRecord> searchAmong(const QList<qint64>& ids, const SearchQuery& query,
                                     Fields fields = Fields::Full, bool* ok = nullptr) const;
    // With a day, also counts the articles published within it, as the Today view lists them.
    UnreadCounts unreadCounts(bool includeHidden = false, std::optional<DayInterval> today = {}) const;
    // Deletes read, unstarred articles published before the retention cutoff, except Read Later and
    // rows a pending action still refers to; leaves a tombstone so a later fetch can't re-insert them.
    int prune(int retentionDays, qint64 now, const QList<qint64>& accountIds = {}, const QList<qint64>& keep = {});

    // Rules that hide articles or act on new ones. Each change re-evaluates what is hidden in one
    // transaction and either applies completely or leaves everything as it was.
    QList<FilterRule> filterRules() const;
    // Whether any rule that hides is enabled. A failed lookup also answers true.
    bool hasActiveFilters() const;
    // Articles rules hide now, read or not.
    std::optional<qint64> hiddenCount() const;
    // A zero id adds the rule. The error explains a rejected or failed change.
    FilterSaveResult saveFilterRule(const FilterRule& rule);
    QString setFilterRuleEnabled(qint64 id, bool enabled);
    bool removeFilterRule(qint64 id);
    FilterPreview previewFilterRule(const FilterRule& rule, int samples = 5) const;
    // Storing an article also stores which acting rules match it, when it is new and not part of a
    // feed's or account's backlog. Later moves and edits do not change that. Run the rules once the
    // server's flags are applied: it marks and stars those articles and clears the matches, in the
    // caller's transaction or its own. With remote feed ids, only for those: articles of the others
    // keep waiting for their flags.
    bool hasArrivedArticles(qint64 accountId) const;
    std::optional<RuleActions> runArrivalRules(qint64 accountId, const std::optional<QSet<QString>>& remoteFeeds = {});
    // A rule whose average match on this library takes longer is too slow to enable.
    struct FilterBudget { qint64 maxAverageNanos = 100'000; int minSamples = 100; };
    static FilterBudget setFilterBudget(FilterBudget budget);   // returns the previous budget
    // How many of the library's newest rows an account or folder page reads before it falls back to
    // its feeds' index: 16 times the page, at least this and at most 32768 (or this, if larger).
    // Returns the previous value.
    static int setOrderedWindow(int rows);
    // For tests: called with the SQL and bind values of the last statement of each article list
    // page that queryArticles reads with one statement, just before it runs: any view, search or
    // not. Not called for an account or folder page read through its window or its feeds. For a
    // search that skips more hidden rows than the page holds, it sees the statement that reads the
    // chosen ids, not the ordered one that chose them. Returns the previous observer.
    using PageQueryObserver = std::function<void(const QString& sql, const QVariantList& binds)>;
    static PageQueryObserver setPageQueryObserver(PageQueryObserver observer);
    // Whether a feed, folder or account view under Unread or Starred, or walking Next unread, reads
    // its feeds' own index instead of the flag's, because the library has a large backlog
    // elsewhere. It changes only which index SQLite reads, never the rows. Held until this Store
    // writes articles or feeds or another connection commits; an answer that read more than
    // minRead index rows is kept up to maxAgeMs regardless.
    std::optional<bool> walksOwnFeeds(const ViewSelector& view) const;
    // cap: past it, with the backlog past twice it, the scope's index is taken without counting on.
    struct DecisionReuse { qint64 minRead = 65536; qint64 maxAgeMs = 30000; qint64 cap = 1 << 20; };
    // Returns the previous setting. minRead and maxAgeMs apply to kept answers at their next lookup,
    // cap to answers counted afterwards.
    static DecisionReuse setDecisionReuse(DecisionReuse reuse);

    // pending actions
    qint64 enqueueAction(const PendingAction& a);
    bool enqueueReads(qint64 accountId, const QList<qint64>& articleIds, qint64 now, bool read);
    QList<PendingAction> pendingActions(qint64 accountId) const;
    QSet<qint64> pendingFeedIds(qint64 accountId, bool includeArticleEdits) const;
    // Consecutive actions of one kind ("read" or "unread") in queue order, paired with the remote article IDs.
    QList<QPair<qint64, QString>> pendingReads(qint64 accountId, qint64 first, qint64 last, int limit,
                                               const QString& action = QStringLiteral("read")) const;
    QList<PendingAction> pendingActionsFor(qint64 accountId, qint64 articleId) const;
    std::optional<PendingAction> pendingAction(qint64 id) const;
    bool hasBulkReadAfter(qint64 accountId, qint64 actionId) const;
    qint64 lastPendingActionId() const;
    int pendingActionCount() const;
    bool claimActions(qint64 accountId, const QList<qint64>& ids);
    void removeAction(qint64 id);
    bool removeActions(const QList<qint64>& ids);
    bool bumpActionAttempts(qint64 id, bool clearClaim = false);
    int dropPoisonedActions(qint64 accountId, int maxAttempts);   // deletes actions at the cap; returns how many

    // Wraps a run of writes in one transaction and coalesces articlesChanged/feedStateChanged/
    // feedsChanged/pendingActionsChanged into a single emission each when the outermost endBulk()
    // runs. Calls nest via m_bulkDepth (only the outermost begin/endBulk pair touches the database
    // transaction — Qt's SQLite driver does not support nested transaction()/commit() calls).
    // Callers doing many writes in a loop (e.g. SyncEngine::applyBatch)
    // should wrap the loop in begin/endBulk so that models listening for these signals re-read once
    // instead of once per row.
    // Only pair a successful beginBulk with endBulk. SQL failures abort the batch.
    // Pass false for other errors. Only a committed batch emits change signals.
    bool beginBulk(bool reserveWriter = false);
    bool endBulk(bool success = true);

    bool publishingImport() const { return m_importThread != nullptr; }
    void finishImport(); // Joins only on shutdown, when the event loop has stopped.
    // Check freshness on the caller's connection under the writer lock.
    // The write callback must own its inputs and touch only the supplied Store.
    void publishImport(QObject* context, const std::function<bool()>& current,
                       std::function<QString(Store&)> write, std::function<void(QString)> done);

signals:
    void importReleased();
    void bulkWriteFailed();
    void feedsChanged();
    // A nonempty flagsOnly set identifies all rows touched by a read/star-only batch.
    void articlesChanged(const QSet<qint64>& markedUnread, const QSet<qint64>& flagsOnly = {});
    void feedStateChanged(qint64 feedId);
    void accountsChanged();
    // A nonempty list means only those IDs were removed. Other changes,
    // including unknown deletions by cascade, require a fresh snapshot.
    void pendingActionsChanged(const QList<qint64>& removedIds);
    void filterRulesChanged();
    void tagsChanged();
    void highlightsChanged(qint64 articleId);

private:
    friend struct AccountFixture;
    qint64 insertAccount(const AccountRecord& a);
    bool exec(QSqlQuery& query, const char* what) const;
    bool connectDatabase(const QString& path, bool readOnly, QString* error);
    bool initializeSchema(QString* error);
    bool writeFeed(const FeedRecord& f);
    qint64 insertFeedRow(const FeedRecord& f);
    bool writeArticles(qint64 feedId, const QList<ParsedItem>& items, qint64 fetchedAt, UpsertResult& result, bool complete);
    qint64 findOrInsertFolder(const FolderRecord& f);
    qint64 insertFolder(const FolderRecord& f);
    bool writeSiblingOrder(const SubscriptionMove& move);
    bool validParent(qint64 accountId, qint64 parentId, qint64 movingId, int height) const;
    enum class Scan { Older, Newer, Unread };
    ArticlePage queryArticles(const ViewSelector& view, const SearchQuery& query, qint64 limit, int offset,
                              Fields fields, const QSet<qint64>& hidden, std::optional<ArticleCursor> after,
                              const QSet<qint64>& sticky, Scan scan = Scan::Older,
                              const QList<qint64>& alsoUnread = {}) const;
    bool visitSavedPages(const QString& tail, const QVariantList& binds, const std::function<bool(const SavedPage&)>& visit) const;
    QString viewWhere(const ViewSelector& view, QVariantList& binds, const QSet<qint64>& sticky = {}) const;
    bool hasOrderedIndex() const;   // schema version 5's articles_published, absent from a version 4 snapshot
    // The feeds a feed, folder or account view covers, as SQL selecting their ids.
    QString scopeFeeds(const ViewSelector& view, QVariantList& binds) const;
    // Whether the feeds feedsSql selects should walk their own index: the library holds over twice
    // as many rows with the filter's flag (Starred: starred, otherwise unread), or both sides
    // exceed the cap (a million rows by default). Also how many index rows deciding read.
    std::optional<std::pair<bool, qint64>> flaggedBacklogExceeds(ViewFilter filter, const QString& feedsSql,
                                                                 const QVariantList& feedBinds) const;
    std::optional<QString> searchMatch(QSqlQuery& snapshot, const ViewSelector& view, const SearchQuery& query,
                                       const QSet<qint64>& hidden = {}, const QSet<qint64>& sticky = {}) const;
    std::optional<QString> unreadWhere(QSqlQuery& snapshot, const ViewSelector& view, QVariantList& binds, const SearchQuery& query,
                                        const QSet<qint64>& excludedAccounts = {}, const ArticleFlagPreviews& previews = {}) const;
    // The rows unreadSnapshot() takes, each with its unread revision and place in list order. False on failure.
    bool visitUnread(const ViewSelector& view, qint64 cutoffFetchedAt, const SearchQuery& query,
                     const QSet<qint64>& excludedAccounts, const ArticleFlagPreviews& previews,
                     const std::function<void(qint64 id, qint64 revision, ArticleCursor at)>& visit) const;
    void signalFeedsChanged();
    void signalArticlesChanged(qint64 markedUnread = 0, qint64 flagId = 0);
    void signalFeedStateChanged(qint64 feedId);
    void signalPendingActionsChanged();
    void signalTagsChanged();
    void signalHighlightsChanged(qint64 articleId);
    bool ensureSavedItem(qint64 articleId, qint64 savedAt = 0);
    std::optional<qint64> tagIdByKey(const QString& key) const;
    TagChange findOrCreateTag(const QString& label);
    int removeScopedActions(const QString& scope);
    // Read Later sync, inside the caller's transaction (ReadLaterJournal.cpp).
    qint64 readLaterNow() const;
    // A saved article as the tables hold it.
    struct ReadLaterLocal {
        qint64 id = 0, savedAt = 0, published = 0;      // seconds
        QString uid, title;
        bool read = false, starred = false;
        std::map<QString, QString> tags;               // key -> label
        QList<HighlightRecord> highlights;
    };
    bool loadReadLaterLocal(const QString& url, std::optional<ReadLaterLocal>& out) const;
    // False on failure; `out` stays empty while sync is off.
    bool loadReadLaterDevice(std::optional<ReadLaterSyncState>& out) const;
    bool saveReadLaterDevice(const ReadLaterSyncState& device);
    bool updateReadLaterDevice(const std::function<void(ReadLaterSyncState&)>& change);
    // Joins a snapshot of another device, or this library's own when adopting.
    ReadLaterApply joinReadLater(const QString& device, const QString& name, const QByteArray& data, bool adopt);
    static bool noteStillShown(const HighlightRecord& existing, const std::optional<QString>& shown, bool* changed);
    // The context, every label and the records of `urls` (all records when urls is null).
    // `unreadable` tells stored state this version cannot read from a failed query.
    // With `skipped`, a record this version cannot read is left out and its link listed there. Without
    // `unreadable` beside it, for a caller that writes nothing back, so is a label.
    bool loadReadLaterLibrary(readlater::Library& library, const QSet<QString>* urls, bool* unreadable = nullptr,
                              QSet<QString>* skipped = nullptr) const;
    // Links marked as changed locally and not yet in the merged state.
    std::optional<QSet<QString>> readLaterMarks() const;
    // Clears every mark but `keep`.
    bool clearReadLaterMarks(const QSet<QString>& keep);
    bool writeReadLaterRecords(const readlater::Library& library, const QSet<QString>& urls);
    // Writes the labels and context that differ from `before`, and relabels local tags to match.
    bool writeReadLaterLabelsAndContext(const readlater::Library& library, const readlater::Library& before);
    bool emitReadLaterOp(ReadLaterSyncState& device, readlater::Library& library, const QJsonObject& op, qint64 now,
                         bool& refused);
    bool journalReadLaterLink(ReadLaterSyncState& device, readlater::Library& library, const QString& url, qint64 now,
                              bool& journaled);
    // `before`: the library before this write; a highlight either knew is one the merge has known.
    bool materializeReadLater(const readlater::Library& library, const QString& url,
                              const readlater::Library* before = nullptr);
    bool journalReadLaterChanges();
    std::optional<qint64> readLaterFeed();
    // Saves the link of an article for a rule. One already saved stays as it is, and one that is no web
    // address is skipped. False on failure.
    bool saveForRule(const ArticleRecord& article, int& saved);
    struct FilterState {
        QList<FilterRule> rules;
        ContentFilter hide, act;
        QSet<qint64> readLaterFeeds;
        bool hides(const FilterInput& article) const;
    };
    // Current rules as seen by this connection's transaction, or nullptr on failure.
    const FilterState* filterState() const;
    std::optional<QList<FilterRule>> loadFilterRules() const;
    std::optional<QSet<qint64>> ruleFeeds(const FilterRule& rule) const;
    // Recompute the flag of every article, or of these feeds' articles, inside the caller's transaction.
    QString applyFilterRules(bool enforceBudget, const QList<qint64>& feeds = {});
    bool refilterMovedFeeds();
    // `otherGuid` is another key that the article may have had in a local feed.
    bool noteArrival(qint64 articleId, const QList<qint64>& rules, const QString& otherGuid = {});
    qint64 writeRemoteArticle(const ArticleRecord& a, qint64 uniqueInAccount, bool preserveMissingUrl);
    bool writeFolderMove(qint64 id, std::optional<qint64> parentId, const QString& newTitle);
    qint64 writeSubscription(const FeedRecord& f);
    bool writeFeedUpdate(const FeedRecord& f);
    bool writeFeedDetails(const FeedRecord& f, bool move);
    // Runs a write in one transaction with what endBulk adds to it, or in the caller's.
    bool inTransaction(const std::function<bool()>& write);
    int filterRuleCount() const;
    // The preview of a valid rule. Also shows whether the rule is quick enough for this library.
    FilterPreview scanFilterRule(FilterRule rule, int samples) const;
    QString changeFilterRules(const std::function<QString()>& write, bool enforceBudget);

    OpenError m_openError = OpenError::None;
    bool m_readLaterJournal = false;     // a writable library at the current schema
    std::function<qint64()> m_readLaterClock;
    QThread* m_importThread = nullptr;
    int m_busyTimeout = 0;
    QSqlDatabase m_db;
    QString m_connectionName;
    int m_bulkDepth = 0;
    quint64 m_bulkSerial = 0;
    QSet<qint64> m_suppliedFeeds;           // server feeds that brought an article in this transaction
    mutable quint64 m_filterSerial = 0;     // m_bulkSerial when m_filterState was read, 0 = stale
    mutable std::shared_ptr<const FilterState> m_filterState;
    bool m_pendingRulesChanged = false;
    bool m_pendingTagsChanged = false;
    QSet<qint64> m_pendingHighlights;
    mutable bool m_bulkFailed = false;  // failed lookups also invalidate the transaction
    mutable std::optional<bool> m_orderedIndex;
    quint64 m_writeStamp = 0;                       // every article or feed change this Store signals
    struct BacklogDecision { bool answer = false; qint64 read = 0, at = 0; quint64 stamp = 0; std::optional<qint64> version; };
    mutable QHash<QString, BacklogDecision> m_backlogDecisions;
    bool m_pendingSyncResult = false;
    bool m_pendingFeedsChanged = false;
    bool m_pendingArticlesChanged = false;
    bool m_pendingQueueChanged = false;
    QList<qint64> m_removedActions;
    QSet<qint64> m_pendingUnread, m_pendingFlags;
    QSet<qint64> m_pendingFeedStateChanged;
};

}
