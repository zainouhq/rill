#pragma once
#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QString>
#include <QStringList>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

// Read Later sync, transport-independent (RILL-57): the versioned format and the merge from
// docs/superpowers/specs/read-later-sync.md, ported from the RILL-56 prototype
// (tests/fixtures/readlater-sync/rlsync.py) and checked against it by tst_readlatermerge.
//
// The library is a state-based CRDT with one record per saved link. Every component of a record
// (a save, a value of read, starred, title or a tag, a delete, a highlight, a note version, a
// highlight removal) carries the dot ("device:seq") of the op that made it, and the library
// carries the dots it has applied (its context). A join keeps a component both sides hold, and one
// only one side holds unless the other side has already seen its dot. So:
// - read, starred, title and each tag keep every value no later write saw; the latest by hybrid
//   logical clock (HLC) shows;
// - each note keeps every concurrent text: one shows, the rest are conflicting copies;
// - a delete removes only the saves it saw and never discards annotations it did not see;
// - only a save the delete never saw (an explicit re-save) brings an item back.
// Joining is commutative, associative and idempotent: applying the same ops in any order, any
// number of times, gives the same library. Nothing here touches storage or the network.
namespace rill::readlater {

inline constexpr char kFormat[] = "rill-readlater-sync";
inline constexpr int kFormatVersion = 1;
inline constexpr char kExportFormat[] = "rill-readlater-export";

inline constexpr qint64 kDayMs = 24LL * 60 * 60 * 1000;
inline constexpr qint64 kRetentionMs = 180 * kDayMs;   // tombstones
inline constexpr qint64 kMaxClockAheadMs = kDayMs;    // an op dated further ahead waits ("not yet")
inline constexpr int kSegmentMaxOps = 500;
// A segment is cut once its ops hold this much text, long before a reader's limit on a file.
inline constexpr qint64 kSegmentMaxText = 2 * 1024 * 1024;

// What one op may carry, in UTF-16 code units. A refused op stops its device's journal, so a local
// op is always made within these (titles are cut, longer links are not journaled).
inline constexpr int kMaxUrlLength = 8192;
inline constexpr int kMaxTitleLength = 1000;
inline constexpr int kMaxLabelLength = 256;       // Store keeps 64 code points; a pair each at most
inline constexpr int kMaxQuoteLength = 20000;     // Store::kMaxHighlightLength
inline constexpr int kMaxContextLength = 1000;    // a highlight's prefix and suffix
inline constexpr int kMaxNoteLength = 10000;      // Store::kMaxNoteLength
inline constexpr int kMaxIdLength = 128;          // uids, highlight ids, text hashes
// A tag key is the label folded for compatibility forms, which can grow a 64-character label
// eighteenfold (U+FDFA).
inline constexpr int kMaxTagKeyLength = 2048;
inline constexpr int kMaxDeviceIdLength = 64;
inline constexpr int kMaxListEntries = 4096;      // dots an op names (origin, bases, replaces), devices it saw
// Concurrent note versions are not capped: a cap that drops versions cannot agree across devices
// once an edit replaces some of them, and agreeing matters more than bounding a flood.

using Context = std::map<QString, qint64>;     // device -> highest applied sequence

struct Hlc {
    qint64 ms = 0, counter = 0;
    QString device;
    bool operator<(const Hlc& o) const;
    bool operator==(const Hlc& o) const = default;
};

struct Register { QJsonValue value; Hlc hlc; };              // bool, or the title's text
using Registers = std::map<QString, Register>;               // dot -> value
struct Save { qint64 savedAt = 0; QString uid; };            // savedAt in milliseconds
struct Deletion { Hlc hlc; Context seen; };
struct Anchor {
    QString dot, quote, prefix, suffix;
    qint64 start = 0, end = 0;
    QString textHash;
};
struct NoteVersion { QString text; Hlc hlc; };
struct Highlight {
    std::optional<Anchor> made;
    std::optional<QString> hdot, noteQuote;                  // the highlight's own dot and quote, for notes
    std::map<QString, NoteVersion> notes;
    std::set<QString> superseded;
    std::map<QString, Context> removals;
};
struct Record {
    QString url;
    std::set<QString> origin;
    std::map<QString, Save> saves;
    Registers title, read, starred;
    std::map<QString, Registers> tags;                       // tag key -> values
    std::set<QString> replaced;                              // "<register>|<dot>"
    std::map<QString, Deletion> deletes;
    std::map<QString, Highlight> highlights;                 // highlight uid -> highlight
};
struct Label { QString label; Hlc hlc; QString dot; };
struct Library {
    std::map<QString, Record> items;                         // link -> record
    std::map<QString, Label> labels;                         // tag key -> label
    Context ctx;
};

// ---- dots and contexts

// {device, seq}, or nullopt for anything that is not "<device>:<decimal>".
std::optional<std::pair<QString, qint64>> parseDot(const QString& dot);
QString makeDot(const QString& device, qint64 seq);
bool covered(const QString& dot, const Context& ctx);
Context vmax(const Context& a, const Context& b);
bool validDeviceId(QStringView id);
// A tag's label as the local tags table holds it: Store's normalization and length.
QString localTagLabel(const QString& label, const QString& key);
// A link sync carries: http or https with a host, within kMaxUrlLength.
bool syncableLink(const QString& url);

// ---- the merge

Library join(const Library& left, const Library& right);
// join(state, the op as a delta), touching only the op's record and label. The op must have passed
// checkOp; the result is the same however often and in whatever order ops arrive.
void applyOp(Library& state, const QJsonObject& op);
// The library with tombstones older than the retention dropped, together with everything their
// deletes saw. What the deleting devices never saw stays: notes as recovered notes.
Library compact(const Library& state, qint64 nowMs, qint64 retentionMs = kRetentionMs);

// ---- what a reader sees

struct HighlightView {
    QString id;
    std::optional<QString> quote, note;
    QStringList conflicts;                       // other texts of the note, sorted
    std::optional<Anchor> anchor;                // as made (not in toJson)
    std::optional<Hlc> noteHlc;                  // the shown note's clock (not in toJson)
    QStringList noteDots;                        // of the versions with the shown note's text (not in toJson)
    QList<QStringList> conflictDots;             // the same for each of the conflicts (not in toJson)
};
// The note as the app's tables hold it: the latest text, then each conflicting copy under a heading.
// The app shows one note per highlight, so every text in it is one the person has seen: an edit, a
// clear or a removal then replaces all of them knowingly, and none is lost unseen.
inline constexpr char kConflictHeading[] = "\u2014 Conflicting copy from another device \u2014";
// Copies that would take it past kMaxNoteLength are left out (and stay, unseen); `dots` are the
// versions it shows, the ones a local edit replaces.
struct ShownNote { QString text; QStringList dots; };
ShownNote shownNote(const HighlightView& highlight);

struct ItemView {
    QString uid;                                 // the lowest of uids
    QStringList uids;
    QString url, title;                          // the link when there is no title
    qint64 savedAt = 0, lastSavedAt = 0;         // first and last save, ms (lastSavedAt not in toJson)
    bool read = false, starred = false;
    QStringList tags;                            // labels, sorted
    std::vector<std::pair<QString, QString>> tagKeys;   // key -> label (not in toJson)
    QList<HighlightView> highlights;             // by start, then id
};
struct DeletedView { QString url; QList<HighlightView> recoverable; };
struct RecoveredView { QString url; QList<HighlightView> notes; };
struct LibraryView {
    QList<ItemView> items;                       // by link
    QList<DeletedView> deleted;
    QList<RecoveredView> recovered;
};
LibraryView view(const Library& state);
// One link's part of view(): whether it is saved (item), deleted with notes or recovered.
struct LinkView {
    std::optional<ItemView> item;
    std::optional<DeletedView> deleted;
    std::optional<RecoveredView> recovered;
};
LinkView linkView(const Library& state, const QString& url);
QJsonObject toJson(const LibraryView& view);                // the prototype's view, without clocks or dots
QJsonObject exportLibrary(const LibraryView& view);         // rill-readlater-export version 1

// ---- local ops (what a device makes). Each returns the op without its dot and clock: stamp() adds
// them. The library is the device's own, before the op.

// uid: the item's uid when the link has no save yet (a re-save keeps the record's own).
QJsonObject saveOp(const Library& state, const QString& url, const QString& uid, const std::optional<QString>& title,
                   qint64 savedAtMs);
QJsonObject setOp(const Library& state, const QString& url, const QString& field, const QJsonValue& value);
QJsonObject tagOp(const Library& state, const QString& url, const QString& label, const QString& key, bool on);
QJsonObject highlightOp(const Library& state, const QString& url, const QString& hid, const Anchor& anchor);
// `seen`: the versions the person was shown (all live versions when not given).
QJsonObject noteOp(const Library& state, const QString& url, const QString& hid, const QString& text,
                   const std::optional<QStringList>& seen = std::nullopt);
QJsonObject unhighlightOp(const Library& state, const QString& url, const QString& hid);
QJsonObject deleteOp(const Library& state, const QString& url);
QJsonObject stamp(QJsonObject op, const QString& device, qint64 seq, const Hlc& hlc);

// A device's hybrid logical clock: never behind what it has seen, so an edit made after seeing
// another orders after it even when the wall clock runs behind.
struct Clock {
    qint64 ms = 0, counter = 0;
    Hlc tick(qint64 wallMs, const QString& device);
    void observe(qint64 otherMs, qint64 otherCounter);
};

// ---- the format

// Empty when the op is one this version applies exactly: a known type with every field present and
// of the right type, within the limits above, made by `device` as its op `seq`, for an http or
// https link. With nowMs, also refuses a clock more than kMaxClockAheadMs ahead of it.
// `ahead`, when given, says whether the only problem is a clock too far ahead ("not yet").
QString checkOp(const QJsonValue& op, const QString& device, qint64 seq, std::optional<qint64> nowMs = {},
                bool* ahead = nullptr);
// At most `max` UTF-16 code units, never ending in half a surrogate pair.
QString clipText(const QString& text, int max);

QJsonValue toJson(const Library& state);
QJsonObject recordToJson(const Record& record);
// The library a snapshot carries, or why it has not the expected shape.
std::optional<Library> libraryFromJson(const QJsonValue& json, QString* error = nullptr);
std::optional<Record> recordFromJson(const QString& url, const QJsonValue& json, QString* error = nullptr);
std::optional<Label> labelFromJson(const QJsonValue& json);
QJsonArray labelToJson(const Label& label);

// The highest op of `device` that an op or a library names: in a dot, a replaced entry or a context.
// More than that device has made means another installation uses its id.
qint64 highestSeqOf(const QJsonObject& op, const QString& device);
qint64 highestSeqOf(const Library& library, const QString& device);

// Keys sorted, no whitespace, UTF-8.
QByteArray canonical(const QJsonObject& object);
QByteArray canonical(const QJsonValue& value);

// Why a file applied nothing. Unreadable, Ahead and Gap may resolve on a later try ("not yet");
// Newer needs a newer Rill; Invalid needs the writer to publish again. Duplicate: the file has seen
// ops of this library it never published, so another installation may be using its device id.
enum class Refusal { None, Unreadable, Newer, Invalid, Ahead, Gap, Duplicate };
struct Decoded {
    QJsonObject body;
    Refusal refusal = Refusal::None;
    QString error;
    bool ok() const { return refusal == Refusal::None; }
};
// The envelope every file is: {format, version, kind, device, body, sha256}. The body travels as
// JSON text and the checksum covers that text's UTF-8 bytes as written, so a reader never
// re-serializes to check it. The checksum detects damage, not forgery.
QByteArray encode(const QString& kind, const QString& device, const QJsonObject& body, int version = kFormatVersion);
Decoded decode(const QByteArray& data, const QString& kind, const QString& device);

struct Segment {
    qint64 first = 0, last = 0;
    QList<QJsonObject> ops;
};
// A journal segment: the device's ops first..last. Its name and bytes depend only on the ops.
QByteArray encodeSegment(const QString& device, const QList<QJsonObject>& ops);
// Every op checked; one that cannot be applied refuses the whole segment.
struct DecodedSegment : Decoded { Segment segment; };
DecodedSegment decodeSegment(const QByteArray& data, const QString& device, std::optional<qint64> nowMs = {});
QString segmentName(qint64 first, qint64 last);
std::optional<std::pair<qint64, qint64>> parseSegmentName(const QString& name);

struct Snapshot { Library library; qint64 hlcMs = 0, hlcCounter = 0; };
QByteArray encodeSnapshot(const QString& device, const Library& library, qint64 hlcMs, qint64 hlcCounter);
struct DecodedSnapshot : Decoded { Snapshot snapshot; };
DecodedSnapshot decodeSnapshot(const QByteArray& data, const QString& device, std::optional<qint64> nowMs = {});
// A rewritten snapshot never reuses a name: the name carries a hash of its bytes.
QString snapshotName(qint64 seq, const QByteArray& data);
// Whether `name` is the name a snapshot of exactly these bytes is published under.
bool snapshotNameMatches(const QString& name, const QByteArray& data);
// The writer's last op in a snapshot's name, or nullopt for a name no snapshot has.
std::optional<qint64> parseSnapshotName(const QString& name);

// A device's progress: its last published op, what it has applied, the snapshot it announces (empty
// for none) and when it wrote this.
struct Head {
    qint64 seq = 0;
    Context ctx;
    qint64 hlcMs = 0, hlcCounter = 0, updatedMs = 0;
    QString snapshot;
};
QByteArray encodeHead(const QString& device, const Head& head);
struct DecodedHead : Decoded { Head head; };
DecodedHead decodeHead(const QByteArray& data, const QString& device);

// ---- a new device id

// How many of `ops`, one device's in order, `library` provably holds: those from the start that it shows
// under the same dot with the same content. A later one it shows proves nothing about one before it: two
// forks of a library can make the same edit after different ones. Too few loses nothing, as the rest is sent
// again under a new id; one too many would lose an edit on every device.
qsizetype sharedOps(const QList<QJsonObject>& ops, const Library& library);

// Ops from:after+1 and later become to:1, to:2...: this library's unpublished ops under a new device
// id, after another installation was found using the old one. No other device has seen them, so
// renaming them everywhere (dots, clocks, replaced values and what deletes had seen) loses nothing.
struct Renumbering { QString from; qint64 after = 0; QString to; };
Library renumbered(const Library& library, const Renumbering& change);
QJsonObject renumbered(QJsonObject op, const Renumbering& change);

}
