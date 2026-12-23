#include "ReadLaterMerge.h"
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QUrl>
#include <algorithm>
#include <tuple>
#include "Url.h"
#include "store/Store.h"

// A port of tests/fixtures/readlater-sync/rlsync.py. Function names and their order follow the
// prototype so the two can be read side by side; tst_readlatermerge replays the prototype's random
// histories and checks that both reach the same libraries, byte for byte.

namespace rill::readlater {

bool Hlc::operator<(const Hlc& o) const { return std::tie(ms, counter, device) < std::tie(o.ms, o.counter, o.device); }

// ---- dots and contexts --------------------------------------------------------------------------

std::optional<std::pair<QString, qint64>> parseDot(const QString& dot) {
    const auto colon = dot.lastIndexOf(QLatin1Char(':'));
    if (colon < 0) return std::nullopt;
    const QStringView seq = QStringView(dot).mid(colon + 1);
    if (seq.isEmpty() || seq.size() > 18) return std::nullopt;
    for (QChar c : seq) if (c < QLatin1Char('0') || c > QLatin1Char('9')) return std::nullopt;
    return std::make_pair(dot.left(colon), seq.toLongLong());
}

QString makeDot(const QString& device, qint64 seq) { return device + QLatin1Char(':') + QString::number(seq); }

bool covered(const QString& dot, const Context& ctx) {
    const auto parts = parseDot(dot);
    if (!parts) return false;
    const auto it = ctx.find(parts->first);
    return parts->second <= (it == ctx.end() ? 0 : it->second);
}

Context vmax(const Context& a, const Context& b) {
    Context out = a;
    for (const auto& [k, v] : b) {
        auto& slot = out[k];
        if (v > slot) slot = v;
    }
    return out;
}

static qint64 ctxGet(const Context& ctx, const QString& device) {
    const auto it = ctx.find(device);
    return it == ctx.end() ? 0 : it->second;
}

bool validDeviceId(QStringView id) {
    // A path component on the storage: letters, digits, dot, dash and underscore, not "." or "..".
    if (id.isEmpty() || id.size() > kMaxDeviceIdLength || id == QLatin1String(".") || id == QLatin1String(".."))
        return false;
    return std::all_of(id.begin(), id.end(), [](QChar c) {
        return (c >= QLatin1Char('a') && c <= QLatin1Char('z')) || (c >= QLatin1Char('A') && c <= QLatin1Char('Z'))
               || (c >= QLatin1Char('0') && c <= QLatin1Char('9')) || c == QLatin1Char('.') || c == QLatin1Char('-')
               || c == QLatin1Char('_');
    });
}

// Python truthiness for an optional text: present and not empty.
static bool truthy(const std::optional<QString>& s) { return s && !s->isEmpty(); }

// ---- records and join ---------------------------------------------------------------------------

template <class V>
static std::map<QString, V> joinComponents(const std::map<QString, V>& a, const Context& aCtx,
                                           const std::map<QString, V>& b, const Context& bCtx) {
    std::map<QString, V> out;
    for (const auto& [dot, v] : a)
        if (b.count(dot) || !covered(dot, bCtx)) out.emplace(dot, v);
    for (const auto& [dot, v] : b)
        if (!a.count(dot) && !covered(dot, aCtx)) out.emplace(dot, v);
    return out;
}

static QString entry(const QString& reg, const QString& dot) { return reg + QLatin1Char('|') + dot; }

// A register keeps every value no later write saw; a reader shows the latest by HLC. `replaced`
// holds "<register>|<dot>" entries: one op's dot can make values in two registers.
static std::optional<QJsonValue> registerValue(const Registers& components, const std::set<QString>& replaced,
                                               const QString& reg) {
    const Register* best = nullptr;
    for (const auto& [d, v] : components) {
        if (replaced.count(entry(reg, d))) continue;
        if (!best || best->hlc < v.hlc) best = &v;
    }
    if (!best) return std::nullopt;
    return best->value;
}

static QStringList liveDots(const Registers& components, const std::set<QString>& replaced, const QString& reg) {
    QStringList out;
    for (const auto& [d, v] : components)
        if (!replaced.count(entry(reg, d))) out << entry(reg, d);
    std::sort(out.begin(), out.end());
    return out;
}

static bool pyTruthy(const QJsonValue& v) {
    if (v.isBool()) return v.toBool();
    if (v.isString()) return !v.toString().isEmpty();
    if (v.isDouble()) return v.toDouble() != 0;
    return !v.isNull() && !v.isUndefined();
}

static std::optional<Highlight> joinHighlight(const Highlight* pa, const Context& aCtx, const Highlight* pb,
                                              const Context& bCtx) {
    static const Highlight empty;
    const Highlight& a = pa ? *pa : empty;
    const Highlight& b = pb ? *pb : empty;
    Highlight out;
    // Two origins for one highlight: a library was copied and both copies sent it. Every device keeps the
    // same one, whichever arrived first.
    if (a.made && b.made) out.made = b.made->dot < a.made->dot ? b.made : a.made;
    else if (a.made && !covered(a.made->dot, bCtx)) out.made = a.made;
    else if (b.made && !covered(b.made->dot, aCtx)) out.made = b.made;
    out.noteQuote = truthy(a.noteQuote) ? a.noteQuote : b.noteQuote;
    out.hdot = truthy(a.hdot) ? a.hdot : b.hdot;
    const Context ctx = vmax(aCtx, bCtx);
    std::set<QString> superseded = a.superseded;
    superseded.insert(b.superseded.begin(), b.superseded.end());
    // A note version an edit replaced is gone for good; its entry is kept only until the context
    // covers its dot, after which any copy that turns up is dropped by the join itself.
    for (auto& [d, v] : joinComponents(a.notes, aCtx, b.notes, bCtx))
        if (!superseded.count(d)) out.notes.emplace(d, v);
    out.removals = joinComponents(a.removals, aCtx, b.removals, bCtx);
    for (const auto& d : superseded)
        if (!covered(d, ctx)) out.superseded.insert(d);
    if (!(out.made || !out.notes.empty() || !out.removals.empty() || !out.superseded.empty())) return std::nullopt;
    return out;
}

static Registers liveOnly(const QString& reg, Registers components, const std::set<QString>& replaced) {
    for (auto it = components.begin(); it != components.end();)
        it = replaced.count(entry(reg, it->first)) ? components.erase(it) : std::next(it);
    return components;
}

static bool emptyRecord(const Record& r) {
    return r.saves.empty() && r.title.empty() && r.read.empty() && r.starred.empty() && r.tags.empty()
           && r.deletes.empty() && r.highlights.empty() && r.replaced.empty();
}

static std::optional<Record> joinItem(const Record* pa, const Context& aCtx, const Record* pb, const Context& bCtx) {
    static const Record empty;
    const Record& a = pa ? *pa : empty;
    const Record& b = pb ? *pb : empty;
    Record out;
    out.url = !a.url.isEmpty() ? a.url : b.url;
    out.origin = a.origin;
    out.origin.insert(b.origin.begin(), b.origin.end());
    for (const auto& [d, v] : a.saves) out.origin.insert(d);
    for (const auto& [d, v] : b.saves) out.origin.insert(d);
    out.saves = joinComponents(a.saves, aCtx, b.saves, bCtx);
    const Context ctx = vmax(aCtx, bCtx);
    std::set<QString> replaced = a.replaced;
    replaced.insert(b.replaced.begin(), b.replaced.end());
    out.title = liveOnly(QStringLiteral("title"), joinComponents(a.title, aCtx, b.title, bCtx), replaced);
    out.read = liveOnly(QStringLiteral("read"), joinComponents(a.read, aCtx, b.read, bCtx), replaced);
    out.starred = liveOnly(QStringLiteral("starred"), joinComponents(a.starred, aCtx, b.starred, bCtx), replaced);
    std::set<QString> keys;
    for (const auto& [k, v] : a.tags) keys.insert(k);
    for (const auto& [k, v] : b.tags) keys.insert(k);
    static const Registers none;
    for (const auto& key : keys) {
        const auto ia = a.tags.find(key), ib = b.tags.find(key);
        auto value = liveOnly(QStringLiteral("tag:") + key,
                              joinComponents(ia == a.tags.end() ? none : ia->second, aCtx,
                                             ib == b.tags.end() ? none : ib->second, bCtx),
                              replaced);
        if (!value.empty()) out.tags.emplace(key, std::move(value));
    }
    // A replaced value is dropped at once. Its entry stays only until the context covers the value's
    // dot: from then on a late copy of it is dropped by the join, so the list does not grow.
    for (const auto& e : replaced) {
        const auto bar = e.lastIndexOf(QLatin1Char('|'));
        if (!covered(e.mid(bar + 1), ctx)) out.replaced.insert(e);
    }
    out.deletes = joinComponents(a.deletes, aCtx, b.deletes, bCtx);
    std::set<QString> hids;
    for (const auto& [h, v] : a.highlights) hids.insert(h);
    for (const auto& [h, v] : b.highlights) hids.insert(h);
    for (const auto& hid : hids) {
        const auto ia = a.highlights.find(hid), ib = b.highlights.find(hid);
        auto h = joinHighlight(ia == a.highlights.end() ? nullptr : &ia->second, aCtx,
                               ib == b.highlights.end() ? nullptr : &ib->second, bCtx);
        if (h) out.highlights.emplace(hid, std::move(*h));
    }
    if (emptyRecord(out)) return std::nullopt;
    return out;
}

static const Label& lww(const Label& a, const Label& b) { return b.hlc < a.hlc || a.hlc == b.hlc ? a : b; }

Library join(const Library& left, const Library& right) {
    Library out;
    std::set<QString> urls;
    for (const auto& [u, r] : left.items) urls.insert(u);
    for (const auto& [u, r] : right.items) urls.insert(u);
    for (const auto& url : urls) {
        const auto il = left.items.find(url), ir = right.items.find(url);
        auto rec = joinItem(il == left.items.end() ? nullptr : &il->second, left.ctx,
                            ir == right.items.end() ? nullptr : &ir->second, right.ctx);
        if (rec) out.items.emplace(url, std::move(*rec));
    }
    for (const auto& [k, v] : left.labels) {
        const auto ir = right.labels.find(k);
        out.labels.emplace(k, ir == right.labels.end() ? v : lww(v, ir->second));
    }
    for (const auto& [k, v] : right.labels)
        if (!left.labels.count(k)) out.labels.emplace(k, v);
    out.ctx = vmax(left.ctx, right.ctx);
    return out;
}

// ---- ops: each one is a small state (a delta) joined into the library ---------------------------

static Hlc hlcFrom(const QJsonValue& v) {
    const auto a = v.toArray();
    return {a.at(0).toInteger(), a.at(1).toInteger(), a.at(2).toString()};
}

static QJsonArray hlcToJson(const Hlc& h) { return {h.ms, h.counter, h.device}; }

static std::set<QString> stringSet(const QJsonValue& v) {
    std::set<QString> out;
    for (const auto& x : v.toArray()) out.insert(x.toString());
    return out;
}

static Context ctxFrom(const QJsonValue& v) {
    Context out;
    const auto o = v.toObject();
    for (auto it = o.begin(); it != o.end(); ++it) out[it.key()] = it.value().toInteger();
    return out;
}

static QJsonObject ctxToJson(const Context& ctx) {
    QJsonObject o;
    for (const auto& [k, v] : ctx) o.insert(k, v);
    return o;
}

static std::optional<QString> optString(const QJsonObject& o, const QString& key) {
    const auto v = o.value(key);
    if (!v.isString()) return std::nullopt;
    return v.toString();
}

static QString tagKeyOf(const QJsonObject& op) {
    const QString key = op.value(QStringLiteral("key")).toString();
    return !key.isEmpty() ? key : Store::tagKey(op.value(QStringLiteral("label")).toString());
}

static Library opDelta(const QJsonObject& op) {
    Library delta;
    const QString kind = op.value(QStringLiteral("type")).toString();
    const QString dot = op.value(QStringLiteral("dot")).toString();
    const Hlc hlc = hlcFrom(op.value(QStringLiteral("hlc")));
    const QString url = op.value(QStringLiteral("url")).toString();
    // A record per link, the identity Rill already deduplicates saves by (guid = url). Each save
    // carries its uid: a link saved on two devices before they met has two, in one record.
    Record item;
    item.url = url;
    item.origin = stringSet(op.value(QStringLiteral("origin")));
    item.replaced = stringSet(op.value(QStringLiteral("replaces")));
    if (kind == QLatin1String("save")) {
        item.saves[dot] = {op.value(QStringLiteral("saved_at")).toInteger(), op.value(QStringLiteral("uid")).toString()};
        item.read[dot] = {QJsonValue(false), hlc};
        const auto title = optString(op, QStringLiteral("title"));
        if (truthy(title)) item.title[dot] = {QJsonValue(*title), hlc};
    } else if (kind == QLatin1String("set")) {
        const QString field = op.value(QStringLiteral("field")).toString();
        Registers& reg = field == QLatin1String("read") ? item.read : field == QLatin1String("starred") ? item.starred : item.title;
        reg[dot] = {op.value(QStringLiteral("value")), hlc};
    } else if (kind == QLatin1String("tag")) {
        const QString key = tagKeyOf(op);          // the sender's key: Unicode tables differ
        const bool on = op.value(QStringLiteral("on")).toBool();
        item.tags[key][dot] = {QJsonValue(on), hlc};
        // The label as the sender wrote it: normalizing it again here, with this device's Unicode
        // tables, could show one tag under two labels on two devices.
        if (on) delta.labels[key] = {op.value(QStringLiteral("label")).toString(), hlc, dot};
    } else if (kind == QLatin1String("highlight")) {
        Highlight h;
        h.made = Anchor{dot, op.value(QStringLiteral("quote")).toString(), op.value(QStringLiteral("prefix")).toString(),
                        op.value(QStringLiteral("suffix")).toString(), op.value(QStringLiteral("start")).toInteger(),
                        op.value(QStringLiteral("end")).toInteger(), op.value(QStringLiteral("text_hash")).toString()};
        item.highlights[op.value(QStringLiteral("hid")).toString()] = std::move(h);
    } else if (kind == QLatin1String("note")) {
        Highlight h;
        h.noteQuote = optString(op, QStringLiteral("quote"));
        h.hdot = optString(op, QStringLiteral("hdot"));     // the highlight's own dot: tells pending from collected
        h.notes[dot] = {op.value(QStringLiteral("text")).toString(), hlc};
        h.superseded = stringSet(op.value(QStringLiteral("bases")));
        item.highlights[op.value(QStringLiteral("hid")).toString()] = std::move(h);
    } else if (kind == QLatin1String("unhighlight")) {
        Highlight h;
        h.removals[dot] = ctxFrom(op.value(QStringLiteral("seen")));
        item.highlights[op.value(QStringLiteral("hid")).toString()] = std::move(h);
    } else if (kind == QLatin1String("delete")) {
        item.deletes[dot] = {hlc, ctxFrom(op.value(QStringLiteral("seen")))};
    }
    delta.items.emplace(url, std::move(item));
    return delta;
}

void applyOp(Library& state, const QJsonObject& op) {
    // join(state, delta) for the op's record and label only: a delta's context is empty, so every
    // record it does not name comes through the join unchanged.
    const Library delta = opDelta(op);
    for (const auto& [url, rec] : delta.items) {
        const auto it = state.items.find(url);
        auto joined = joinItem(it == state.items.end() ? nullptr : &it->second, state.ctx, &rec, {});
        if (joined) state.items[url] = std::move(*joined);
        else if (it != state.items.end()) state.items.erase(it);
    }
    for (const auto& [key, label] : delta.labels) {
        const auto it = state.labels.find(key);
        if (it == state.labels.end()) state.labels.emplace(key, label);
        else it->second = lww(it->second, label);
    }
    const auto parts = parseDot(op.value(QStringLiteral("dot")).toString());
    if (parts) {
        auto& seq = state.ctx[parts->first];
        seq = std::max(seq, parts->second);
    }
}

// ---- what a reader sees -------------------------------------------------------------------------

namespace {

struct NoteState {
    std::optional<QString> note;
    QStringList dots, conflicts;            // dots: of every version with the shown text
    QList<QStringList> conflictDots;
    std::optional<Hlc> hlc;
};

NoteState noteView(const Highlight& h) {
    std::vector<std::tuple<Hlc, QString, const NoteVersion*>> live;
    for (const auto& [d, v] : h.notes)
        if (!h.superseded.count(d)) live.push_back({v.hlc, d, &v});
    if (live.empty()) return {};
    std::sort(live.begin(), live.end(), [](const auto& x, const auto& y) { return std::get<0>(y) < std::get<0>(x); });
    NoteState out{std::get<2>(live[0])->text, {std::get<1>(live[0])}, {}, {}, std::get<0>(live[0])};
    // Conflicting copies by text (then dot), the order the prototype lists them in.
    std::vector<std::pair<QString, QString>> copies;
    for (size_t i = 1; i < live.size(); ++i) copies.push_back({std::get<2>(live[i])->text, std::get<1>(live[i])});
    std::sort(copies.begin(), copies.end());
    // The same text written twice, or sent by two copies of one library, is no conflict.
    for (const auto& [text, dot] : copies) {
        if (text == *out.note) {
            out.dots << dot;
        } else if (!out.conflicts.isEmpty() && out.conflicts.last() == text) {
            out.conflictDots.last() << dot;
        } else {
            out.conflicts << text;
            out.conflictDots << QStringList{dot};
        }
    }
    return out;
}

QStringList annotationDots(const Highlight& h) {
    QStringList out;
    for (const auto& [d, v] : h.notes) out << d;
    if (h.made) out << h.made->dot;
    return out;
}

Context deletesSeen(const std::map<QString, Deletion>& deletes) {
    Context seen;
    for (const auto& [d, v] : deletes) seen = vmax(seen, v.seen);
    return seen;
}

Context removalsSeen(const std::map<QString, Context>& removals) {
    Context seen;
    for (const auto& [d, v] : removals) seen = vmax(seen, v);
    return seen;
}

bool highlightAlive(const Highlight& h) {
    if (!h.made) return false;            // a note whose highlight has not arrived yet, or was removed
    if (h.removals.empty()) return true;
    const Context seen = removalsSeen(h.removals);
    for (const auto& d : annotationDots(h))
        if (!covered(d, seen)) return true;
    return false;
}

// The highlights and note versions a device that had applied `seen` never saw.
std::map<QString, Highlight> unseenAnnotations(const Record& rec, const Context& seen) {
    std::map<QString, Highlight> out;
    for (const auto& [hid, h] : rec.highlights) {
        if (h.made && !covered(h.made->dot, seen)) {
            out.emplace(hid, h);
            continue;
        }
        std::map<QString, NoteVersion> versions;
        for (const auto& [d, v] : h.notes)
            if (!covered(d, seen)) versions.emplace(d, v);
        if (!versions.empty()) {
            Highlight kept = h;
            kept.notes = std::move(versions);
            out.emplace(hid, std::move(kept));
        }
    }
    return out;
}

// The highlight without the parts a removal saw: what a recovered or recoverable list shows.
Highlight withoutRemoved(const Highlight& h) {
    if (h.removals.empty()) return h;
    const Context seen = removalsSeen(h.removals);
    Highlight out = h;
    out.notes.clear();
    for (const auto& [d, v] : h.notes)
        if (!covered(d, seen)) out.notes.emplace(d, v);
    out.made = h.made && !covered(h.made->dot, seen) ? h.made : std::nullopt;
    return out;
}

HighlightView describeHighlight(const QString& hid, const Highlight& h) {
    const auto note = noteView(h);
    HighlightView out;
    out.id = hid;
    out.quote = h.made ? std::optional<QString>(h.made->quote) : h.noteQuote;
    out.note = note.note;
    out.conflicts = note.conflicts;
    out.anchor = h.made;
    out.noteHlc = note.hlc;
    out.noteDots = note.dots;
    out.conflictDots = note.conflictDots;
    return out;
}

Record merged(const Record& rec) {
    // The record normalized the way the prototype's view reads it (one record per link).
    auto out = joinItem(nullptr, {}, &rec, {});
    return out ? *out : Record{};
}

bool isDeleted(const Record& rec) {
    if (rec.deletes.empty()) return false;
    const Context seen = deletesSeen(rec.deletes);
    for (const auto& [d, v] : rec.saves)
        if (!covered(d, seen)) return false;
    return true;
}

bool allCovered(const std::set<QString>& dots, const Context& ctx) {
    return std::all_of(dots.begin(), dots.end(), [&](const QString& d) { return covered(d, ctx); });
}

}

LinkView linkView(const Library& state, const QString& url) {
    LinkView out;
    const auto found = state.items.find(url);
    if (found == state.items.end()) return out;
    const Record& raw = found->second;
    if (raw.saves.empty()) {
        // Alive only with a save. Otherwise its notes are recovered, once its saves have arrived.
        if (raw.origin.empty() || !allCovered(raw.origin, state.ctx)) return out;
        RecoveredView recovered{url, {}};
        for (const auto& [hid, h] : raw.highlights) {
            const Highlight shown = withoutRemoved(h);
            if (!shown.notes.empty() || shown.made) recovered.notes << describeHighlight(hid, shown);
        }
        if (!recovered.notes.isEmpty()) out.recovered = std::move(recovered);
        return out;
    }
    const Record rec = merged(raw);
    if (isDeleted(rec)) {
        DeletedView deleted{url, {}};
        for (const auto& [hid, h] : unseenAnnotations(rec, deletesSeen(rec.deletes))) {
            const Highlight shown = withoutRemoved(h);
            if (shown.made || !shown.notes.empty()) deleted.recoverable << describeHighlight(hid, shown);
        }
        out.deleted = std::move(deleted);
        return out;
    }
    ItemView item;
    item.url = url;
    for (const auto& [key, value] : rec.tags) {
        const auto v = registerValue(value, rec.replaced, QStringLiteral("tag:") + key);
        if (!v || !pyTruthy(*v)) continue;
        const auto label = state.labels.find(key);
        const QString text = label == state.labels.end() ? key : label->second.label;
        item.tags << text;
        item.tagKeys.push_back({key, text});
    }
    std::sort(item.tags.begin(), item.tags.end());
    std::vector<std::pair<std::pair<qint64, QString>, HighlightView>> shown;
    for (const auto& [hid, h] : rec.highlights)
        if (highlightAlive(h)) shown.push_back({{h.made ? h.made->start : 0, hid}, describeHighlight(hid, h)});
    std::sort(shown.begin(), shown.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
    for (auto& [k, v] : shown) item.highlights << std::move(v);
    std::set<QString> uids;
    qint64 first = std::numeric_limits<qint64>::max(), last = std::numeric_limits<qint64>::min();
    for (const auto& [d, s] : rec.saves) {
        uids.insert(s.uid);
        first = std::min(first, s.savedAt);
        last = std::max(last, s.savedAt);
    }
    for (const auto& u : uids) item.uids << u;
    item.uid = item.uids.first();
    // A note whose highlight's creation is gone (compaction dropped it with a delete the note never
    // saw, before a save the delete never saw kept the item) has nowhere to be shown on the item:
    // list it with the recovered notes. A note whose highlight has not arrived yet waits.
    RecoveredView orphans{url, {}};
    for (const auto& [hid, h] : rec.highlights) {
        if (h.made) continue;
        const Highlight kept = withoutRemoved(h);
        if (kept.notes.empty() || (truthy(h.hdot) && !covered(*h.hdot, state.ctx))) continue;
        auto described = describeHighlight(hid, kept);
        if (described.note) orphans.notes << std::move(described);
    }
    if (!orphans.notes.isEmpty()) out.recovered = std::move(orphans);
    const auto title = registerValue(rec.title, rec.replaced, QStringLiteral("title"));
    item.title = title && pyTruthy(*title) ? title->toString() : url;
    item.savedAt = first;
    item.lastSavedAt = last;
    const auto read = registerValue(rec.read, rec.replaced, QStringLiteral("read"));
    const auto starred = registerValue(rec.starred, rec.replaced, QStringLiteral("starred"));
    item.read = read && pyTruthy(*read);
    item.starred = starred && pyTruthy(*starred);
    out.item = std::move(item);
    return out;
}

ShownNote shownNote(const HighlightView& h) {
    ShownNote out{h.note.value_or(QString()), h.noteDots};
    for (qsizetype i = 0; i < h.conflicts.size(); ++i) {
        const QString copy = (out.text.isEmpty() ? QString() : QStringLiteral("\n\n")) + QString::fromUtf8(kConflictHeading)
                             + QLatin1Char('\n') + h.conflicts.at(i);
        if (out.text.size() + copy.size() > kMaxNoteLength) continue;      // too long to show: it stays unseen
        out.text += copy;
        out.dots << h.conflictDots.at(i);
    }
    return out;
}

LibraryView view(const Library& state) {
    LibraryView out;
    for (const auto& [url, rec] : state.items) {
        auto link = linkView(state, url);
        if (link.item) out.items << std::move(*link.item);
        if (link.deleted) out.deleted << std::move(*link.deleted);
        if (link.recovered) out.recovered << std::move(*link.recovered);
    }
    return out;
}

static QJsonValue optJson(const std::optional<QString>& s) { return s ? QJsonValue(*s) : QJsonValue(QJsonValue::Null); }

static QJsonArray highlightsJson(const QList<HighlightView>& list) {
    QJsonArray out;
    for (const auto& h : list)
        out.append(QJsonObject{{"id", h.id}, {"quote", optJson(h.quote)}, {"note", optJson(h.note)},
                               {"conflicts", QJsonArray::fromStringList(h.conflicts)}});
    return out;
}

QJsonObject toJson(const LibraryView& v) {
    QJsonArray items, deleted, recovered;
    for (const auto& i : v.items)
        items.append(QJsonObject{{"uid", i.uid}, {"uids", QJsonArray::fromStringList(i.uids)}, {"url", i.url},
                                 {"title", i.title}, {"saved_at", i.savedAt}, {"read", i.read}, {"starred", i.starred},
                                 {"tags", QJsonArray::fromStringList(i.tags)}, {"highlights", highlightsJson(i.highlights)}});
    for (const auto& d : v.deleted) deleted.append(QJsonObject{{"url", d.url}, {"recoverable", highlightsJson(d.recoverable)}});
    for (const auto& r : v.recovered) recovered.append(QJsonObject{{"url", r.url}, {"notes", highlightsJson(r.notes)}});
    return {{"items", items}, {"deleted", deleted}, {"recovered", recovered}};
}

QJsonObject exportLibrary(const LibraryView& v) {
    const QJsonObject shown = toJson(v);
    QJsonArray recovered = shown.value(QStringLiteral("recovered")).toArray();
    for (const auto& d : v.deleted)
        if (!d.recoverable.isEmpty()) recovered.append(QJsonObject{{"url", d.url}, {"notes", highlightsJson(d.recoverable)}});
    return {{"format", kExportFormat}, {"version", kFormatVersion}, {"items", shown.value(QStringLiteral("items"))},
            {"recovered_notes", recovered}};
}

// ---- compaction ---------------------------------------------------------------------------------

// The record without its deletes and without every component `seen` covers.
static std::optional<Record> stripSeen(const Record& rec, const Context& seen, const Context& ctx) {
    const auto unseen = [&](const auto& components) {
        std::decay_t<decltype(components)> out;
        for (const auto& [d, v] : components)
            if (!covered(d, seen)) out.emplace(d, v);
        return out;
    };
    Record out;
    out.url = rec.url;
    out.origin = rec.origin;
    for (const auto& [d, v] : rec.saves) out.origin.insert(d);
    out.saves = unseen(rec.saves);
    out.title = unseen(rec.title);
    out.read = unseen(rec.read);
    out.starred = unseen(rec.starred);
    for (const auto& [k, v] : rec.tags) {
        auto kept = unseen(v);
        if (!kept.empty()) out.tags.emplace(k, std::move(kept));
    }
    out.replaced = rec.replaced;        // until covered: a replaced value may still arrive
    for (const auto& [hid, h] : rec.highlights) {
        Highlight kept;
        kept.made = h.made && !covered(h.made->dot, seen) ? h.made : std::nullopt;
        kept.noteQuote = truthy(h.noteQuote) ? h.noteQuote : h.made ? std::optional<QString>(h.made->quote) : std::nullopt;
        kept.notes = unseen(h.notes);
        // A removal the delete saw still goes, unless it covers a note or highlight that stays: then
        // it stays too, or the removed note would come back with the recovered notes. It also stays
        // while this device lacks something it saw: that note may still arrive.
        QStringList keptDots;
        for (const auto& [d, v] : kept.notes) keptDots << d;
        if (kept.made) keptDots << kept.made->dot;
        for (const auto& [d, r] : h.removals) {
            const bool coversKept = std::any_of(keptDots.begin(), keptDots.end(), [&](const QString& x) { return covered(x, r); });
            const bool lacking = std::any_of(r.begin(), r.end(), [&](const auto& kv) { return kv.second > ctxGet(ctx, kv.first); });
            if (!covered(d, seen) || coversKept || lacking) kept.removals.emplace(d, r);
        }
        kept.superseded = h.superseded;
        kept.hdot = truthy(h.hdot) ? h.hdot : h.made ? std::optional<QString>(h.made->dot) : std::nullopt;
        if (kept.made || !kept.notes.empty() || !kept.removals.empty() || !kept.superseded.empty())
            out.highlights.emplace(hid, std::move(kept));
    }
    if (out.saves.empty() && out.title.empty() && out.read.empty() && out.starred.empty() && out.tags.empty()
        && out.highlights.empty() && out.replaced.empty())
        return std::nullopt;
    return out;
}

Library compact(const Library& state, qint64 nowMs, qint64 retentionMs) {
    Library out = state;
    for (const auto& [url, raw] : state.items) {
        if (raw.saves.empty()) continue;
        const Record rec = merged(raw);
        if (!isDeleted(rec)) continue;
        qint64 latest = std::numeric_limits<qint64>::min();
        for (const auto& [d, v] : rec.deletes) latest = std::max(latest, v.hlc.ms);
        if (latest >= nowMs - retentionMs) continue;
        const Context seen = deletesSeen(rec.deletes);
        // Something the delete saw has not reached this device yet. Dropped now, the tombstone could
        // not stop that write when it arrives: keep it until this device has it all.
        if (std::any_of(seen.begin(), seen.end(), [&](const auto& kv) { return kv.second > ctxGet(state.ctx, kv.first); }))
            continue;
        auto kept = stripSeen(raw, seen, state.ctx);
        if (kept) out.items[url] = std::move(*kept);
        else out.items.erase(url);
    }
    // A record whose saves were all collected shows only its notes (as recovered notes). Read,
    // starred, title, tag, delete and removal values left on it by devices that were away can never
    // show again, so they go too; the join drops the same parts on every other device.
    for (auto it = out.items.begin(); it != out.items.end();) {
        const Record& rec = it->second;
        if (!rec.saves.empty() || rec.origin.empty() || !allCovered(rec.origin, state.ctx)) { ++it; continue; }
        std::map<QString, Highlight> highlights;
        for (const auto& [hid, v] : rec.highlights) {
            // Keep a removal while it covers a note that stays, or while this device lacks something
            // it saw: a note it removed may still arrive, and must stay removed.
            QStringList keptDots;
            for (const auto& [d, n] : v.notes) keptDots << d;
            if (v.made) keptDots << v.made->dot;
            std::map<QString, Context> removals;
            for (const auto& [d, r] : v.removals) {
                const bool coversKept = std::any_of(keptDots.begin(), keptDots.end(), [&](const QString& x) { return covered(x, r); });
                const bool lacking = std::any_of(r.begin(), r.end(), [&](const auto& kv) { return kv.second > ctxGet(state.ctx, kv.first); });
                if (coversKept || lacking) removals.emplace(d, r);
            }
            if (v.made || !v.notes.empty() || !v.superseded.empty() || !removals.empty()) {
                Highlight h = v;
                h.removals = std::move(removals);
                highlights.emplace(hid, std::move(h));
            }
        }
        if (!highlights.empty() || !rec.replaced.empty()) {
            Record kept;
            kept.url = rec.url;
            kept.origin = rec.origin;
            kept.highlights = std::move(highlights);
            kept.replaced = rec.replaced;
            it->second = std::move(kept);
            ++it;
        } else {
            it = out.items.erase(it);
        }
    }
    return out;
}

// ---- local ops ----------------------------------------------------------------------------------

static const Record* findRecord(const Library& state, const QString& url) {
    const auto it = state.items.find(url);
    return it == state.items.end() ? nullptr : &it->second;
}

static QString lowestUid(const Record* rec, const QString& fallback) {
    if (!rec || rec->saves.empty()) return fallback;
    QString uid = rec->saves.begin()->second.uid;
    for (const auto& [d, s] : rec->saves) uid = std::min(uid, s.uid);
    return uid;
}

static QJsonArray savesOf(const Record* rec) {
    QJsonArray out;
    if (rec) for (const auto& [d, s] : rec->saves) out.append(d);
    return out;
}

// What every edit of an item carries: its uid, its link and the saves it saw.
static QJsonObject edit(const Library& state, const QString& url, const QString& type) {
    const Record* rec = findRecord(state, url);
    return {{"type", type}, {"uid", lowestUid(rec, {})}, {"url", url}, {"origin", savesOf(rec)}};
}

QJsonObject saveOp(const Library& state, const QString& url, const QString& uid, const std::optional<QString>& title,
                   qint64 savedAtMs) {
    // A deleted item keeps its record: saving it again revives the same uid.
    const Record* raw = findRecord(state, url);
    const bool known = raw && !raw->saves.empty();
    QStringList replaces;
    if (known) {
        const Record rec = merged(*raw);
        replaces = liveDots(rec.read, rec.replaced, QStringLiteral("read"));
        if (title) replaces += liveDots(rec.title, rec.replaced, QStringLiteral("title"));
    }
    return {{"type", "save"}, {"uid", known ? lowestUid(raw, uid) : uid}, {"url", url}, {"title", optJson(title)},
            {"saved_at", savedAtMs}, {"replaces", QJsonArray::fromStringList(replaces)}};
}

QJsonObject setOp(const Library& state, const QString& url, const QString& field, const QJsonValue& value) {
    QJsonObject op = edit(state, url, QStringLiteral("set"));
    const Record* raw = findRecord(state, url);
    const Record rec = raw ? merged(*raw) : Record{};
    // A register write names the values it replaces, so a reader never has to guess which of two
    // values came later causally, and removing one never brings back what it replaced.
    const Registers& reg = field == QLatin1String("read") ? rec.read : field == QLatin1String("starred") ? rec.starred : rec.title;
    op.insert(QStringLiteral("field"), field);
    op.insert(QStringLiteral("value"), value);
    op.insert(QStringLiteral("replaces"), QJsonArray::fromStringList(liveDots(reg, rec.replaced, field)));
    return op;
}

QJsonObject tagOp(const Library& state, const QString& url, const QString& label, const QString& key, bool on) {
    QJsonObject op = edit(state, url, QStringLiteral("tag"));
    const Record* raw = findRecord(state, url);
    const Record rec = raw ? merged(*raw) : Record{};
    const auto it = rec.tags.find(key);
    static const Registers none;
    op.insert(QStringLiteral("label"), label);
    op.insert(QStringLiteral("key"), key);
    op.insert(QStringLiteral("on"), on);
    op.insert(QStringLiteral("replaces"), QJsonArray::fromStringList(
                                              liveDots(it == rec.tags.end() ? none : it->second, rec.replaced, QStringLiteral("tag:") + key)));
    return op;
}

QJsonObject highlightOp(const Library& state, const QString& url, const QString& hid, const Anchor& a) {
    QJsonObject op = edit(state, url, QStringLiteral("highlight"));
    op.insert(QStringLiteral("hid"), hid);
    op.insert(QStringLiteral("quote"), a.quote);
    op.insert(QStringLiteral("prefix"), a.prefix);
    op.insert(QStringLiteral("suffix"), a.suffix);
    op.insert(QStringLiteral("start"), a.start);
    op.insert(QStringLiteral("end"), a.end);
    op.insert(QStringLiteral("text_hash"), a.textHash);
    return op;
}

QJsonObject noteOp(const Library& state, const QString& url, const QString& hid, const QString& text,
                   const std::optional<QStringList>& seen) {
    QJsonObject op = edit(state, url, QStringLiteral("note"));
    const Record* raw = findRecord(state, url);
    const Record rec = raw ? merged(*raw) : Record{};
    const auto it = rec.highlights.find(hid);
    static const Highlight none;
    const Highlight& h = it == rec.highlights.end() ? none : it->second;
    // Every version shown, the conflicting copies included: editing the note resolves them. A caller
    // that showed only some names those.
    QStringList bases;
    for (const auto& [d, v] : h.notes)
        if (!h.superseded.count(d) && (!seen || seen->contains(d))) bases << d;
    op.insert(QStringLiteral("hid"), hid);
    op.insert(QStringLiteral("text"), text);
    op.insert(QStringLiteral("bases"), QJsonArray::fromStringList(bases));
    op.insert(QStringLiteral("hdot"), h.made ? QJsonValue(h.made->dot) : optJson(h.hdot));
    op.insert(QStringLiteral("quote"), h.made ? QJsonValue(h.made->quote) : optJson(h.noteQuote));
    return op;
}

QJsonObject unhighlightOp(const Library& state, const QString& url, const QString& hid) {
    QJsonObject op = edit(state, url, QStringLiteral("unhighlight"));
    op.insert(QStringLiteral("hid"), hid);
    op.insert(QStringLiteral("seen"), ctxToJson(state.ctx));
    return op;
}

QJsonObject deleteOp(const Library& state, const QString& url) {
    QJsonObject op = edit(state, url, QStringLiteral("delete"));
    op.insert(QStringLiteral("seen"), ctxToJson(state.ctx));
    return op;
}

QJsonObject stamp(QJsonObject op, const QString& device, qint64 seq, const Hlc& hlc) {
    op.insert(QStringLiteral("dot"), makeDot(device, seq));
    op.insert(QStringLiteral("hlc"), hlcToJson(hlc));
    return op;
}

Hlc Clock::tick(qint64 wallMs, const QString& device) {
    if (wallMs > ms) { ms = wallMs; counter = 0; }
    else ++counter;
    return {ms, counter, device};
}

void Clock::observe(qint64 otherMs, qint64 otherCounter) {
    if (std::tie(otherMs, otherCounter) > std::tie(ms, counter)) { ms = otherMs; counter = otherCounter; }
}

// ---- validation ---------------------------------------------------------------------------------

namespace {

// An integer in the JSON text, not a fraction, a boolean or a number past 2^53.
bool isInt(const QJsonValue& v) {
    if (!v.isDouble()) return false;
    const double d = v.toDouble();
    return d == double(v.toInteger(std::numeric_limits<qint64>::min())) && std::abs(d) <= 9007199254740992.0;
}
bool isNonNegInt(const QJsonValue& v) { return isInt(v) && v.toInteger() >= 0; }
// A dot named by data that arrived: its device must be one that could have published.
bool validDot(const QString& d) {
    const auto parts = parseDot(d);
    return parts && validDeviceId(parts->first);
}
bool isDot(const QJsonValue& v) { return v.isString() && validDot(v.toString()); }
bool isDots(const QJsonValue& v) {
    if (!v.isArray()) return false;
    const auto a = v.toArray();
    return std::all_of(a.begin(), a.end(), [](const QJsonValue& d) { return isDot(d); });
}
bool isCtx(const QJsonValue& v) {
    if (!v.isObject()) return false;
    const auto o = v.toObject();
    for (auto it = o.begin(); it != o.end(); ++it)
        if (!validDeviceId(it.key()) || !isNonNegInt(it.value())) return false;
    return true;
}
bool isHlc(const QJsonValue& v) {
    if (!v.isArray()) return false;
    const auto a = v.toArray();
    return a.size() == 3 && isNonNegInt(a.at(0)) && isNonNegInt(a.at(1)) && a.at(2).isString()
           && validDeviceId(a.at(2).toString());
}
bool isReplaces(const QJsonValue& v) {
    if (!v.isArray()) return false;
    const auto a = v.toArray();
    return std::all_of(a.begin(), a.end(), [](const QJsonValue& e) {
        if (!e.isString()) return false;
        const QString s = e.toString();
        const auto bar = s.lastIndexOf(QLatin1Char('|'));
        return bar > 0 && validDot(s.mid(bar + 1));
    });
}
// Valid UTF-16 too: SQLite would store a lone surrogate altered, and the record would no longer
// read back or match its key.
bool shortString(const QJsonValue& v, int max) {
    return v.isString() && v.toString().size() <= max && v.toString().isValidUtf16();
}
bool validKey(const QString& key, int max) { return !key.isEmpty() && key.size() <= max && key.isValidUtf16(); }
// Rill's own rule for a web link (isWebUrl), on the link as Read Later stores it: saved links keep
// decoded characters such as spaces, which a strict parse would refuse.
bool webLink(const QString& url) {
    if (!(url.startsWith(QLatin1String("https://")) || url.startsWith(QLatin1String("http://")))) return false;
    // A link that would show something other than it is (control, zero-width or direction characters)
    // never travels; a local one with them stays local.
    const bool disguised = std::any_of(url.begin(), url.end(), [](QChar c) {
        const auto u = c.unicode();
        // Zero-width joiners (U+200C, U+200D) belong to words in Persian and Indic links and stay.
        return c.category() == QChar::Other_Control || u == 0x200B || u == 0x200E || u == 0x200F || u == 0x061C
               || (u >= 0x202A && u <= 0x202E)
               || (u >= 0x2066 && u <= 0x2069) || u == 0xFEFF;
    });
    // Joiners only after the host: in it, they could make the host that resolves differ from the one shown.
    const qsizetype hostStart = url.indexOf(QLatin1String("://")) + 3;
    qsizetype hostEnd = url.size();
    for (const QChar end : {QLatin1Char('/'), QLatin1Char('?'), QLatin1Char('#')}) {
        const auto at = url.indexOf(end, hostStart);
        if (at >= 0) hostEnd = std::min(hostEnd, at);
    }
    const QStringView host = QStringView(url).mid(hostStart, hostEnd - hostStart);
    const bool joinedHost = host.contains(QChar(0x200C)) || host.contains(QChar(0x200D));
    return !disguised && !joinedHost && url.isValidUtf16() && isWebUrl(QUrl(url));
}

const std::map<QString, QStringList>& opFields() {
    static const std::map<QString, QStringList> fields{
        {"save", {"uid", "saved_at"}}, {"set", {"field", "value"}}, {"tag", {"label", "on"}},
        {"highlight", {"hid", "quote", "prefix", "suffix", "start", "end", "text_hash"}},
        {"note", {"hid", "text"}}, {"unhighlight", {"hid", "seen"}}, {"delete", {"seen"}}};
    return fields;
}

}

QString clipText(const QString& text, int max) {
    if (text.size() <= max) return text;
    QString out = text.left(max);
    if (!out.isEmpty() && out.back().isHighSurrogate()) out.chop(1);     // never half a character
    return out;
}

QString localTagLabel(const QString& label, const QString& key) {
    // Store::tagLabel, then Store's length in code points; a label with nothing left shows its key,
    // put through the same.
    const auto local = [](const QString& text) {
        auto points = Store::tagLabel(text).toUcs4();
        if (points.size() > Store::kMaxTagLength) points.resize(Store::kMaxTagLength);
        return QString::fromUcs4(reinterpret_cast<const char32_t*>(points.constData()), points.size()).trimmed();
    };
    const QString text = local(label);
    if (!text.isEmpty()) return text;
    const QString fromKey = local(key);
    return fromKey.isEmpty() ? clipText(key, Store::kMaxTagLength) : fromKey;
}

bool syncableLink(const QString& url) { return url.size() <= kMaxUrlLength && webLink(url); }

QString checkOp(const QJsonValue& value, const QString& device, qint64 seq, std::optional<qint64> nowMs, bool* ahead) {
    if (ahead) *ahead = false;
    const QString at = QStringLiteral("op %1").arg(seq);
    if (!validDeviceId(device)) return at + QStringLiteral(" comes from an invalid device id");
    if (!value.isObject()) return at + QStringLiteral(" is not an object");
    const QJsonObject op = value.toObject();
    const QString type = op.value(QStringLiteral("type")).toString();
    const auto fields = opFields().find(type);
    if (fields == opFields().end()) return at + QStringLiteral(" has an unknown type");
    if (op.value(QStringLiteral("dot")) != QJsonValue(makeDot(device, seq)) || !op.value(QStringLiteral("url")).isString()
        || !isHlc(op.value(QStringLiteral("hlc"))))
        return at + QStringLiteral(" is malformed");
    const Hlc hlc = hlcFrom(op.value(QStringLiteral("hlc")));
    if (hlc.device != device) return at + QStringLiteral(" carries another device's clock");
    if (nowMs && hlc.ms > *nowMs + kMaxClockAheadMs) {
        if (ahead) *ahead = true;
        return at + QStringLiteral(" is dated ahead of this device's clock");
    }
    const QString url = op.value(QStringLiteral("url")).toString();
    if (!syncableLink(url)) return at + QStringLiteral(" has a link that is not http or https");
    QStringList missing;
    for (const auto& f : fields->second) if (!op.contains(f)) missing << f;
    if (!missing.isEmpty()) return at + QStringLiteral(" (%1) lacks %2").arg(type, missing.join(", "));
    QStringList wrong;
    const auto check = [&](const char* name, bool ok) { if (op.contains(QLatin1String(name)) && !ok) wrong << QLatin1String(name); };
    const auto v = [&](const char* name) { return op.value(QLatin1String(name)); };
    check("uid", shortString(v("uid"), kMaxIdLength) && (type != QLatin1String("save") || !v("uid").toString().isEmpty()));
    // A save is dated by its device's clock at the latest: a later date would pin the item first.
    check("saved_at", isNonNegInt(v("saved_at")) && v("saved_at").toInteger() <= hlc.ms + kMaxClockAheadMs);
    check("label", shortString(v("label"), kMaxLabelLength));
    check("key", shortString(v("key"), kMaxTagKeyLength));
    check("on", v("on").isBool());
    check("hid", shortString(v("hid"), kMaxIdLength) && !v("hid").toString().isEmpty());
    check("quote", (type == QLatin1String("note") && v("quote").isNull())
                       || (shortString(v("quote"), kMaxQuoteLength) && (type != QLatin1String("highlight") || !v("quote").toString().isEmpty())));
    check("prefix", shortString(v("prefix"), kMaxContextLength));
    check("suffix", shortString(v("suffix"), kMaxContextLength));
    check("start", isNonNegInt(v("start")));
    check("end", isNonNegInt(v("end")) && v("end").toInteger() >= v("start").toInteger());
    check("text_hash", shortString(v("text_hash"), kMaxIdLength) && !v("text_hash").toString().isEmpty());
    check("text", shortString(v("text"), kMaxNoteLength));
    check("title", v("title").isNull() || shortString(v("title"), kMaxTitleLength));
    check("hdot", v("hdot").isNull() || isDot(v("hdot")));
    const auto listed = [&](const char* name) {
        const auto x = v(name);
        return (x.isArray() ? x.toArray().size() : x.isObject() ? x.toObject().size() : 0) <= kMaxListEntries;
    };
    check("origin", isDots(v("origin")) && listed("origin"));
    check("bases", isDots(v("bases")) && listed("bases"));
    check("replaces", isReplaces(v("replaces")) && listed("replaces"));
    check("seen", isCtx(v("seen")) && listed("seen"));
    if (type == QLatin1String("set")) {
        const QString field = v("field").toString();
        if (field != QLatin1String("read") && field != QLatin1String("starred") && field != QLatin1String("title"))
            return at + QStringLiteral(" (set) lacks a known field");
        const bool ok = field == QLatin1String("title") ? shortString(v("value"), kMaxTitleLength) : v("value").isBool();
        if (!ok) wrong << QStringLiteral("value");
    }
    // The key as stored: a sender that left it out has it derived here, and folding can grow it.
    if (type == QLatin1String("tag")) {
        const QString key = tagKeyOf(op);
        if (!validKey(key, kMaxTagKeyLength)) wrong << QStringLiteral("key");
        if (v("on").toBool() && v("label").toString().isEmpty()) wrong << QStringLiteral("label");
    }
    if (!wrong.isEmpty()) return at + QStringLiteral(" (%1) has fields of the wrong type: %2").arg(type, wrong.join(", "));
    return {};
}

// ---- library JSON -------------------------------------------------------------------------------

static QJsonObject registersToJson(const Registers& reg) {
    QJsonObject o;
    for (const auto& [d, v] : reg) o.insert(d, QJsonArray{v.value, hlcToJson(v.hlc)});
    return o;
}

static QJsonValue anchorToJson(const std::optional<Anchor>& a) {
    if (!a) return QJsonValue::Null;
    return QJsonObject{{"dot", a->dot}, {"quote", a->quote}, {"prefix", a->prefix}, {"suffix", a->suffix},
                       {"start", a->start}, {"end", a->end}, {"text_hash", a->textHash}};
}

static QJsonArray setToJson(const std::set<QString>& s) {
    QJsonArray out;
    for (const auto& x : s) out.append(x);
    return out;
}

QJsonObject recordToJson(const Record& r) {
    QJsonObject saves, tags, deletes, highlights;
    for (const auto& [d, s] : r.saves) saves.insert(d, QJsonArray{s.savedAt, s.uid});
    for (const auto& [k, v] : r.tags) tags.insert(k, registersToJson(v));
    for (const auto& [d, v] : r.deletes) deletes.insert(d, QJsonObject{{"hlc", hlcToJson(v.hlc)}, {"seen", ctxToJson(v.seen)}});
    for (const auto& [hid, h] : r.highlights) {
        QJsonObject notes, removals;
        for (const auto& [d, n] : h.notes) notes.insert(d, QJsonArray{n.text, hlcToJson(n.hlc)});
        for (const auto& [d, c] : h.removals) removals.insert(d, ctxToJson(c));
        highlights.insert(hid, QJsonObject{{"made", anchorToJson(h.made)}, {"hdot", optJson(h.hdot)},
                                           {"note_quote", optJson(h.noteQuote)}, {"notes", notes},
                                           {"superseded", setToJson(h.superseded)}, {"removals", removals}});
    }
    return {{"url", r.url}, {"origin", setToJson(r.origin)}, {"saves", saves}, {"title", registersToJson(r.title)},
            {"read", registersToJson(r.read)}, {"starred", registersToJson(r.starred)}, {"tags", tags},
            {"replaced", setToJson(r.replaced)}, {"deletes", deletes}, {"highlights", highlights}};
}

QJsonArray labelToJson(const Label& l) { return {l.label, hlcToJson(l.hlc), l.dot}; }

QJsonValue toJson(const Library& state) {
    QJsonObject items, labels;
    for (const auto& [url, r] : state.items) items.insert(url, recordToJson(r));
    for (const auto& [k, l] : state.labels) labels.insert(k, labelToJson(l));
    return QJsonObject{{"items", items}, {"labels", labels}, {"ctx", ctxToJson(state.ctx)}};
}

namespace {

// The first shape problem found. Parsing goes on after one (QJsonValue reads of the wrong type are
// harmless) and the caller discards the result.
thread_local QString t_bad;

QStringList keysOf(const QJsonObject& o) { return o.keys(); }

void need(bool ok, const char* what) { if (!ok && t_bad.isEmpty()) t_bad = QLatin1String(what); }

std::set<QString> dotSet(const QJsonValue& v, const char* what) {
    need(isDots(v), what);
    return stringSet(v);
}

Registers registersFrom(const QJsonValue& v, bool text) {
    need(v.isObject(), "register");
    Registers out;
    const auto o = v.toObject();
    for (auto it = o.begin(); it != o.end(); ++it) {
        need(validDot(it.key()) && it.value().isArray(), "register");
        const auto a = it.value().toArray();
        need(a.size() == 2 && isHlc(a.at(1)) && (text ? shortString(a.at(0), kMaxTitleLength) : a.at(0).isBool()), "register");
        out[it.key()] = {a.at(0), hlcFrom(a.at(1))};
    }
    return out;
}

Highlight highlightFrom(const QJsonValue& v) {
    static const QStringList keys{"hdot", "made", "note_quote", "notes", "removals", "superseded"};
    need(v.isObject() && keysOf(v.toObject()) == keys, "highlight");
    const auto o = v.toObject();
    Highlight h;
    h.superseded = dotSet(o.value("superseded"), "highlight");
    need(o.value("notes").isObject() && o.value("removals").isObject(), "highlight");
    const auto notes = o.value("notes").toObject();
    for (auto it = notes.begin(); it != notes.end(); ++it) {
        const auto a = it.value().toArray();
        need(validDot(it.key()) && it.value().isArray() && a.size() == 2 && shortString(a.at(0), kMaxNoteLength)
                 && isHlc(a.at(1)),
             "highlight");
        h.notes[it.key()] = {a.at(0).toString(), hlcFrom(a.at(1))};
    }
    const auto removals = o.value("removals").toObject();
    for (auto it = removals.begin(); it != removals.end(); ++it) {
        need(validDot(it.key()) && isCtx(it.value()), "highlight");
        h.removals[it.key()] = ctxFrom(it.value());
    }
    need(o.value("hdot").isNull() || isDot(o.value("hdot")), "highlight");
    if (o.value("hdot").isString()) h.hdot = o.value("hdot").toString();
    need(o.value("note_quote").isNull() || shortString(o.value("note_quote"), kMaxQuoteLength), "highlight");
    if (o.value("note_quote").isString()) h.noteQuote = o.value("note_quote").toString();
    const auto made = o.value("made");
    if (!made.isNull()) {
        static const QStringList madeKeys{"dot", "end", "prefix", "quote", "start", "suffix", "text_hash"};
        need(made.isObject() && keysOf(made.toObject()) == madeKeys, "highlight");
        const auto m = made.toObject();
        // The limits checkOp sets on a highlight op: a snapshot carries nothing an op could not.
        need(isDot(m.value("dot")) && shortString(m.value("quote"), kMaxQuoteLength) && !m.value("quote").toString().isEmpty()
                 && !m.value("text_hash").toString().isEmpty()
                 && shortString(m.value("prefix"), kMaxContextLength) && shortString(m.value("suffix"), kMaxContextLength)
                 && isNonNegInt(m.value("start")) && isNonNegInt(m.value("end"))
                 && m.value("end").toInteger() >= m.value("start").toInteger()
                 && shortString(m.value("text_hash"), kMaxIdLength),
             "highlight");
        h.made = Anchor{m.value("dot").toString(), m.value("quote").toString(), m.value("prefix").toString(),
                        m.value("suffix").toString(), m.value("start").toInteger(), m.value("end").toInteger(),
                        m.value("text_hash").toString()};
    }
    return h;
}

Record recordFrom(const QString& url, const QJsonValue& v) {
    static const QStringList keys{"deletes", "highlights", "origin", "read", "replaced", "saves", "starred", "tags", "title", "url"};
    need(v.isObject() && keysOf(v.toObject()) == keys, "record");
    const auto o = v.toObject();
    need(o.value("url") == QJsonValue(url) && syncableLink(url), "record");
    Record r;
    r.url = url;
    r.origin = dotSet(o.value("origin"), "record metadata");
    need(isReplaces(o.value("replaced")), "record metadata");
    r.replaced = stringSet(o.value("replaced"));
    need(o.value("saves").isObject(), "saves");
    const auto saves = o.value("saves").toObject();
    for (auto it = saves.begin(); it != saves.end(); ++it) {
        const auto a = it.value().toArray();
        need(validDot(it.key()) && it.value().isArray() && a.size() == 2 && isNonNegInt(a.at(0))
                 && shortString(a.at(1), kMaxIdLength) && !a.at(1).toString().isEmpty(),
             "saves");
        r.saves[it.key()] = {a.at(0).toInteger(), a.at(1).toString()};
    }
    r.title = registersFrom(o.value("title"), true);
    r.read = registersFrom(o.value("read"), false);
    r.starred = registersFrom(o.value("starred"), false);
    need(o.value("tags").isObject(), "register");
    const auto tags = o.value("tags").toObject();
    for (auto it = tags.begin(); it != tags.end(); ++it) {
        need(validKey(it.key(), kMaxTagKeyLength), "register");
        r.tags[it.key()] = registersFrom(it.value(), false);
    }
    need(o.value("deletes").isObject(), "deletes");
    const auto deletes = o.value("deletes").toObject();
    for (auto it = deletes.begin(); it != deletes.end(); ++it) {
        const auto d = it.value().toObject();
        need(validDot(it.key()) && it.value().isObject() && isHlc(d.value("hlc")) && isCtx(d.value("seen")), "deletes");
        r.deletes[it.key()] = {hlcFrom(d.value("hlc")), ctxFrom(d.value("seen"))};
    }
    need(o.value("highlights").isObject(), "highlights");
    const auto highlights = o.value("highlights").toObject();
    for (auto it = highlights.begin(); it != highlights.end(); ++it) {
        need(validKey(it.key(), kMaxIdLength), "highlights");
        r.highlights[it.key()] = highlightFrom(it.value());
    }
    return r;
}

}

std::optional<Label> labelFromJson(const QJsonValue& v) {
    if (!v.isArray()) return std::nullopt;
    const auto a = v.toArray();
    if (a.size() != 3 || !shortString(a.at(0), kMaxLabelLength) || !isHlc(a.at(1)) || !isDot(a.at(2))) return std::nullopt;
    return Label{a.at(0).toString(), hlcFrom(a.at(1)), a.at(2).toString()};
}

std::optional<Record> recordFromJson(const QString& url, const QJsonValue& json, QString* error) {
    t_bad.clear();
    Record r = recordFrom(url, json);
    if (t_bad.isEmpty()) return r;
    if (error) *error = QStringLiteral("record is malformed: ") + t_bad;
    return std::nullopt;
}

std::optional<Library> libraryFromJson(const QJsonValue& json, QString* error) {
    t_bad.clear();
    const auto o = json.toObject();
    need(json.isObject() && o.value("items").isObject() && o.value("labels").isObject() && isCtx(o.value("ctx")),
         "top level");
    Library lib;
    lib.ctx = ctxFrom(o.value("ctx"));
    const auto items = o.value("items").toObject();
    for (auto it = items.begin(); it != items.end() && t_bad.isEmpty(); ++it) lib.items[it.key()] = recordFrom(it.key(), it.value());
    const auto labels = o.value("labels").toObject();
    for (auto it = labels.begin(); it != labels.end() && t_bad.isEmpty(); ++it) {
        auto label = labelFromJson(it.value());
        need(label.has_value() && validKey(it.key(), kMaxTagKeyLength), "label");
        if (label) lib.labels[it.key()] = std::move(*label);
    }
    if (t_bad.isEmpty()) return lib;
    if (error) *error = QStringLiteral("snapshot is malformed: ") + t_bad;
    return std::nullopt;
}

namespace {
struct Highest {
    const QString& device;
    qint64 seq = 0;
    void dot(const QString& d) {
        const auto parts = parseDot(d);
        if (parts && parts->first == device) seq = std::max(seq, parts->second);
    }
    void entry(const QString& e) { dot(e.mid(e.lastIndexOf(QLatin1Char('|')) + 1)); }
    void ctx(const Context& c) {
        const auto it = c.find(device);
        if (it != c.end()) seq = std::max(seq, it->second);
    }
    template <class M> void keys(const M& m) { for (const auto& [d, v] : m) dot(d); }
};
}

qint64 highestSeqOf(const QJsonObject& op, const QString& device) {
    Highest h{device};
    h.dot(op.value("dot").toString());
    for (const char* list : {"origin", "bases"})
        for (const auto& d : op.value(QLatin1String(list)).toArray()) h.dot(d.toString());
    for (const auto& e : op.value("replaces").toArray()) h.entry(e.toString());
    if (op.value("hdot").isString()) h.dot(op.value("hdot").toString());
    h.ctx(ctxFrom(op.value("seen")));
    return h.seq;
}

qint64 highestSeqOf(const Library& library, const QString& device) {
    Highest h{device};
    h.ctx(library.ctx);
    for (const auto& [k, l] : library.labels) h.dot(l.dot);
    for (const auto& [url, r] : library.items) {
        for (const auto& d : r.origin) h.dot(d);
        for (const auto& e : r.replaced) h.entry(e);
        h.keys(r.saves); h.keys(r.title); h.keys(r.read); h.keys(r.starred);
        for (const auto& [k, t] : r.tags) h.keys(t);
        for (const auto& [d, del] : r.deletes) { h.dot(d); h.ctx(del.seen); }
        for (const auto& [hid, hl] : r.highlights) {
            if (hl.made) h.dot(hl.made->dot);
            if (hl.hdot) h.dot(*hl.hdot);
            h.keys(hl.notes);
            for (const auto& d : hl.superseded) h.dot(d);
            for (const auto& [d, c] : hl.removals) { h.dot(d); h.ctx(c); }
        }
    }
    return h.seq;
}

// ---- files --------------------------------------------------------------------------------------

QByteArray canonical(const QJsonObject& object) { return QJsonDocument(object).toJson(QJsonDocument::Compact); }

QByteArray canonical(const QJsonValue& value) {
    // QJsonDocument writes only objects and arrays; a scalar goes through a one-element array.
    if (value.isObject()) return canonical(value.toObject());
    if (value.isArray()) return QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact);
    const QByteArray wrapped = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return wrapped.mid(1, wrapped.size() - 2);
}

static QString sha256Hex(const QByteArray& data) {
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

QByteArray encode(const QString& kind, const QString& device, const QJsonObject& body, int version) {
    const QByteArray text = canonical(body);
    return canonical(QJsonObject{{"format", kFormat}, {"version", version}, {"kind", kind}, {"device", device},
                                 {"body", QString::fromUtf8(text)}, {"sha256", sha256Hex(text)}});
}

Decoded decode(const QByteArray& data, const QString& kind, const QString& device) {
    Decoded out;
    const auto refuse = [&](Refusal r, const QString& why) {
        out.refusal = r;
        out.error = why;
        return out;
    };
    QJsonParseError parse;
    const auto doc = QJsonDocument::fromJson(data, &parse);
    if (parse.error != QJsonParseError::NoError || !doc.isObject())
        return refuse(Refusal::Unreadable, QStringLiteral("unreadable %1: %2").arg(kind, parse.errorString()));
    const auto o = doc.object();
    if (o.value("format") != QJsonValue(kFormat) || o.value("kind") != QJsonValue(kind))
        return refuse(Refusal::Unreadable, QStringLiteral("not a %1").arg(kind));
    if (!isInt(o.value("version")) || o.value("version").toInteger() < 1) return refuse(Refusal::Unreadable, QStringLiteral("no version"));
    if (o.value("version").toInteger() > kFormatVersion)
        return refuse(Refusal::Newer, QStringLiteral("%1 version %2 is newer than %3").arg(kind).arg(o.value("version").toInteger()).arg(kFormatVersion));
    if (o.value("device") != QJsonValue(device))
        return refuse(Refusal::Invalid, QStringLiteral("%1 belongs to %2, found under %3").arg(kind, o.value("device").toString(), device));
    if (!o.value("body").isString() || sha256Hex(o.value("body").toString().toUtf8()) != o.value("sha256").toString())
        return refuse(Refusal::Unreadable, QStringLiteral("%1 checksum mismatch").arg(kind));
    const auto body = QJsonDocument::fromJson(o.value("body").toString().toUtf8(), &parse);
    if (parse.error != QJsonParseError::NoError || !body.isObject())
        return refuse(Refusal::Unreadable, QStringLiteral("unreadable %1 body").arg(kind));
    out.body = body.object();
    return out;
}

QByteArray encodeSegment(const QString& device, const QList<QJsonObject>& ops) {
    QJsonArray list;
    for (const auto& op : ops) list.append(op);
    const qint64 first = ops.isEmpty() ? 0 : parseDot(ops.first().value("dot").toString()).value_or(std::pair<QString, qint64>{}).second;
    const qint64 last = ops.isEmpty() ? 0 : parseDot(ops.last().value("dot").toString()).value_or(std::pair<QString, qint64>{}).second;
    return encode(QStringLiteral("segment"), device, {{"first", first}, {"last", last}, {"ops", list}});
}

DecodedSegment decodeSegment(const QByteArray& data, const QString& device, std::optional<qint64> nowMs) {
    DecodedSegment out;
    static_cast<Decoded&>(out) = decode(data, QStringLiteral("segment"), device);
    if (!out.ok()) return out;
    const auto refuse = [&](Refusal r, const QString& why) {
        out.refusal = r;
        out.error = why;
        out.segment = {};
        return out;
    };
    const auto ops = out.body.value("ops");
    const auto first = out.body.value("first"), last = out.body.value("last");
    if (!ops.isArray() || !isNonNegInt(first) || !isNonNegInt(last) || first.toInteger() < 1
        || last.toInteger() < first.toInteger() || ops.toArray().size() != last.toInteger() - first.toInteger() + 1
        || ops.toArray().size() > kSegmentMaxOps)
        return refuse(Refusal::Invalid, QStringLiteral("segment does not match its range"));
    out.segment.first = first.toInteger();
    out.segment.last = last.toInteger();
    const auto list = ops.toArray();
    for (qsizetype i = 0; i < list.size(); ++i) {
        bool ahead = false;
        const QString error = checkOp(list.at(i), device, out.segment.first + i, nowMs, &ahead);
        if (!error.isEmpty()) return refuse(ahead ? Refusal::Ahead : Refusal::Invalid, error);
        out.segment.ops << list.at(i).toObject();
    }
    return out;
}

QString segmentName(qint64 first, qint64 last) {
    return QStringLiteral("seg-%1-%2.json").arg(first, 12, 10, QLatin1Char('0')).arg(last, 12, 10, QLatin1Char('0'));
}

std::optional<std::pair<qint64, qint64>> parseSegmentName(const QString& name) {
    static const QRegularExpression pattern(QStringLiteral("^seg-(\\d{1,18})-(\\d{1,18})\\.json\\z"));
    const auto m = pattern.match(name);
    if (!m.hasMatch()) return std::nullopt;
    return std::make_pair(m.captured(1).toLongLong(), m.captured(2).toLongLong());
}

QByteArray encodeSnapshot(const QString& device, const Library& library, qint64 hlcMs, qint64 hlcCounter) {
    return encode(QStringLiteral("snapshot"), device, {{"state", toJson(library)}, {"hlc", QJsonArray{hlcMs, hlcCounter}}});
}

DecodedSnapshot decodeSnapshot(const QByteArray& data, const QString& device, std::optional<qint64> nowMs) {
    DecodedSnapshot out;
    static_cast<Decoded&>(out) = decode(data, QStringLiteral("snapshot"), device);
    if (!out.ok()) return out;
    const auto clock = out.body.value("hlc").toArray();
    if (!out.body.value("hlc").isArray() || clock.size() != 2 || !isNonNegInt(clock.at(0)) || !isNonNegInt(clock.at(1))) {
        out.refusal = Refusal::Invalid;
        out.error = QStringLiteral("snapshot is malformed: clock");
        return out;
    }
    if (nowMs && clock.at(0).toInteger() > *nowMs + kMaxClockAheadMs) {
        out.refusal = Refusal::Ahead;
        out.error = QStringLiteral("snapshot is dated ahead of this device's clock");
        return out;
    }
    QString error;
    auto library = libraryFromJson(out.body.value("state"), &error);
    if (!library) {
        out.refusal = Refusal::Invalid;
        out.error = error;
        return out;
    }
    // As for ops: no save dated past the writer's clock, which has seen every op in it.
    for (const auto& [url, record] : library->items)
        for (const auto& [dot, save] : record.saves)
            if (save.savedAt > clock.at(0).toInteger() + kMaxClockAheadMs) {
                out.refusal = Refusal::Invalid;
                out.error = QStringLiteral("snapshot is malformed: a save dated past its clock");
                return out;
            }
    out.snapshot = {std::move(*library), clock.at(0).toInteger(), clock.at(1).toInteger()};
    return out;
}

std::optional<qint64> parseSnapshotName(const QString& name) {
    static const QRegularExpression pattern(QStringLiteral("^snap-(\\d{1,18})-[0-9a-f]{16}\\.json\\z"));
    const auto m = pattern.match(name);
    if (!m.hasMatch()) return std::nullopt;
    return m.captured(1).toLongLong();
}

bool snapshotNameMatches(const QString& name, const QByteArray& data) {
    const auto seq = parseSnapshotName(name);
    return seq && name == snapshotName(*seq, data);
}

QString snapshotName(qint64 seq, const QByteArray& data) {
    return QStringLiteral("snap-%1-%2.json").arg(seq, 12, 10, QLatin1Char('0'))
        .arg(sha256Hex(data).left(16));
}

QByteArray encodeHead(const QString& device, const Head& head) {
    return encode(QStringLiteral("head"), device,
                  {{"seq", head.seq}, {"ctx", ctxToJson(head.ctx)}, {"hlc", QJsonArray{head.hlcMs, head.hlcCounter}},
                   {"updated_ms", head.updatedMs},
                   {"snapshot", head.snapshot.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(head.snapshot)}});
}

DecodedHead decodeHead(const QByteArray& data, const QString& device) {
    DecodedHead out;
    static_cast<Decoded&>(out) = decode(data, QStringLiteral("head"), device);
    if (!out.ok()) return out;
    const auto snapshot = out.body.value("snapshot");
    // The name becomes part of a request path, so it is checked like one.
    if (!isNonNegInt(out.body.value("seq")) || !isCtx(out.body.value("ctx")) || !isNonNegInt(out.body.value("updated_ms"))
        || !(snapshot.isNull() || (snapshot.isString() && parseSnapshotName(snapshot.toString())))) {
        out.refusal = Refusal::Invalid;
        out.error = QStringLiteral("head is malformed");
        return out;
    }
    const auto clock = out.body.value("hlc").toArray();
    out.head = {out.body.value("seq").toInteger(), ctxFrom(out.body.value("ctx")), clock.at(0).toInteger(),
                clock.at(1).toInteger(), out.body.value("updated_ms").toInteger(), snapshot.toString()};
    return out;
}

// ---- a new device id -----------------------------------------------------------------------------

namespace {
struct Renamer {
    const Renumbering& change;
    std::optional<qint64> moved(const QString& dot) const {
        const auto parts = parseDot(dot);
        if (!parts || parts->first != change.from || parts->second <= change.after) return std::nullopt;
        return parts->second - change.after;
    }
    QString dot(const QString& d) const {
        const auto seq = moved(d);
        return seq ? makeDot(change.to, *seq) : d;
    }
    // "<register>|<dot>": a tag's register can itself contain the separator.
    QString entry(const QString& e) const {
        const auto bar = e.lastIndexOf(QLatin1Char('|'));
        return e.left(bar + 1) + dot(e.mid(bar + 1));
    }
    Hlc hlc(const QString& ofDot, Hlc h) const {
        if (moved(ofDot)) h.device = change.to;
        return h;
    }
    Context ctx(Context c) const {
        const auto it = c.find(change.from);
        if (it == c.end() || it->second <= change.after) return c;
        const qint64 beyond = it->second - change.after;
        if (change.after > 0) it->second = change.after; else c.erase(it);
        c[change.to] = beyond;
        return c;
    }
    std::set<QString> dots(const std::set<QString>& in) const {
        std::set<QString> out;
        for (const auto& d : in) out.insert(dot(d));
        return out;
    }
    Registers registers(const Registers& in) const {
        Registers out;
        for (const auto& [d, r] : in) out[dot(d)] = {r.value, hlc(d, r.hlc)};
        return out;
    }
    QJsonArray list(const QJsonArray& in, bool entries) const {
        QJsonArray out;
        for (const auto& v : in) out.append(entries ? entry(v.toString()) : dot(v.toString()));
        return out;
    }
};
}

Library renumbered(const Library& library, const Renumbering& change) {
    const Renamer to{change};
    Library out;
    out.ctx = to.ctx(library.ctx);
    for (const auto& [key, l] : library.labels) out.labels[key] = {l.label, to.hlc(l.dot, l.hlc), to.dot(l.dot)};
    for (const auto& [url, r] : library.items) {
        Record n;
        n.url = r.url;
        n.origin = to.dots(r.origin);
        for (const auto& [d, save] : r.saves) n.saves[to.dot(d)] = save;
        n.title = to.registers(r.title);
        n.read = to.registers(r.read);
        n.starred = to.registers(r.starred);
        for (const auto& [key, tag] : r.tags) n.tags[key] = to.registers(tag);
        for (const auto& e : r.replaced) n.replaced.insert(to.entry(e));
        for (const auto& [d, gone] : r.deletes) n.deletes[to.dot(d)] = {to.hlc(d, gone.hlc), to.ctx(gone.seen)};
        for (const auto& [id, h] : r.highlights) {
            Highlight& m = n.highlights[id];
            m.made = h.made;
            if (m.made) m.made->dot = to.dot(h.made->dot);
            m.hdot = h.hdot ? std::optional<QString>(to.dot(*h.hdot)) : std::nullopt;
            m.noteQuote = h.noteQuote;
            for (const auto& [d, note] : h.notes) m.notes[to.dot(d)] = {note.text, to.hlc(d, note.hlc)};
            m.superseded = to.dots(h.superseded);
            for (const auto& [d, seen] : h.removals) m.removals[to.dot(d)] = to.ctx(seen);
        }
        out.items[url] = std::move(n);
    }
    return out;
}

QJsonObject renumbered(QJsonObject op, const Renumbering& change) {
    const Renamer to{change};
    const QString dot = op.value("dot").toString();
    if (to.moved(dot)) {
        auto clock = op.value("hlc").toArray();
        clock[2] = change.to;
        op.insert("hlc", clock);
    }
    op.insert("dot", to.dot(dot));
    for (const char* key : {"origin", "bases"})
        if (op.contains(QLatin1String(key))) op.insert(QLatin1String(key), to.list(op.value(QLatin1String(key)).toArray(), false));
    if (op.contains("replaces")) op.insert("replaces", to.list(op.value("replaces").toArray(), true));
    if (op.value("hdot").isString()) op.insert("hdot", to.dot(op.value("hdot").toString()));
    if (op.contains("seen")) op.insert("seen", ctxToJson(to.ctx(ctxFrom(op.value("seen")))));
    return op;
}

qsizetype sharedOps(const QList<QJsonObject>& ops, const Library& library) {
    for (qsizetype n = 0; n < ops.size(); ++n) {
        const auto& op = ops.at(n);
        const auto text = [&](const char* key) { return op.value(QLatin1String(key)).toString(); };
        const auto record = library.items.find(text("url"));
        if (record == library.items.end()) return n;
        const Record& r = record->second;
        const QString dot = text("dot"), type = text("type");
        const auto clock = op.value("hlc").toArray();
        const auto same = [&](const Hlc& hlc) { return hlc.ms == clock.at(0).toInteger() && hlc.counter == clock.at(1).toInteger(); };
        // The content too: two forks of a library can give different edits one dot and even one clock.
        const auto set = [&](const Registers& reg, const QJsonValue& value) {
            const auto it = reg.find(dot);
            return it != reg.end() && same(it->second.hlc) && it->second.value == value;
        };
        bool shared = false;
        if (type == QLatin1String("save")) {
            const auto it = r.saves.find(dot);
            shared = it != r.saves.end() && it->second.uid == text("uid") && it->second.savedAt == op.value("saved_at").toInteger();
        } else if (type == QLatin1String("set")) {
            const QString field = text("field");
            shared = set(field == QLatin1String("title") ? r.title : field == QLatin1String("read") ? r.read : r.starred, op.value("value"));
        } else if (type == QLatin1String("tag")) {
            const auto it = r.tags.find(text("key"));
            shared = it != r.tags.end() && set(it->second, op.value("on"));
        } else if (type == QLatin1String("delete")) {
            const auto it = r.deletes.find(dot);
            shared = it != r.deletes.end() && same(it->second.hlc) && it->second.seen == ctxFrom(op.value("seen"));
        } else if (const auto h = r.highlights.find(text("hid")); h != r.highlights.end()) {
            const auto note = h->second.notes.find(dot);
            const auto removal = h->second.removals.find(dot);
            shared = type == QLatin1String("highlight") ? h->second.made && h->second.made->dot == dot
                   : type == QLatin1String("note")
                       ? note != h->second.notes.end() && same(note->second.hlc) && note->second.text == text("text")
                       : removal != h->second.removals.end() && removal->second == ctxFrom(op.value("seen"));
        }
        if (!shared) return n;
    }
    return ops.size();
}

}
