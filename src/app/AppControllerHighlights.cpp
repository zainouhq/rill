#include "AppController.h"
#include "reader/ArticleDocument.h"
#include <QDateTime>
#include <algorithm>
#include <tuple>

using namespace rill;

// Highlights and notes on saved articles. The article view reads the shown document's normalized
// text (highlightScript()) and asks where each highlight goes in it. A highlight whose quote is not
// found once, in enough of its context, is listed as not found and kept, never dropped or guessed.
// Like tags, writes are refused while an import holds the writer.

namespace {
const QString kImporting = QStringLiteral("Wait for the import to finish, then try again.");
const QString kNoteChanged = QStringLiteral("The note changed meanwhile. Look at it again first.");
const QString kSavedOnly = QStringLiteral("Highlights are for Read Later. Save this article with L, then highlight the saved copy there.");

QVariantMap rowFor(const HighlightRecord& h, const QVariant& placed, qint64 start, qint64 end) {
    return {{"id", itemKey(h.id)}, {"uid", h.uid}, {"quote", h.quote}, {"note", h.note},
            {"start", start}, {"end", end}, {"placed", placed}};
}

struct Placed { HighlightRecord record; HighlightPlacement at; };

// Every stored highlight of the article, placed in `text` (whose hash is `hash`) where it can be.
std::optional<QList<Placed>> place(const Store& store, qint64 articleId, const QString& text, const QString& hash) {
    const auto stored = store.highlights(articleId);
    if (!stored) return std::nullopt;
    const auto placements = rill::placeHighlights(text, hash, *stored);
    QList<Placed> out;
    for (qsizetype i = 0; i < stored->size(); ++i) out.append({stored->at(i), placements[i]});
    return out;
}
}

QString AppController::highlightScript() const { return rill::highlightScript(); }

QVariant AppController::highlights(const QVariant& articleId) {
    const auto stored = m_store.highlights(articleId.toLongLong());
    if (!stored) return {};
    QVariantList out;
    for (const auto& h : *stored) out << rowFor(h, QVariant(), h.start, h.end);
    return out;
}

QVariant AppController::placeHighlights(const QVariant& articleIdValue, const QString& text) {
    const auto articleId = articleIdValue.toLongLong();
    const QString hash = highlightTextHash(text);
    const auto placed = place(m_store, articleId, text, hash);
    if (!placed) return {};
    // Keep where a moved highlight was found, so the next time the same text opens it is exact. Its
    // context stays the one it was made in: the reference if the text changes again. An import
    // holds the writer: placing works all the same and the anchor is stored next time.
    QList<HighlightRecord> moved;
    for (const auto& p : *placed) {
        if (!p.at.placed || !p.at.moved) continue;
        auto anchor = p.record;
        anchor.start = p.at.start;
        anchor.end = p.at.end;
        anchor.textHash = hash;
        moved.append(anchor);
    }
    if (!moved.isEmpty() && !m_store.publishingImport()) m_store.moveHighlights(moved);

    QList<Placed> found, missing;
    for (const auto& p : *placed) (p.at.placed ? found : missing).append(p);
    std::stable_sort(found.begin(), found.end(), [](const Placed& a, const Placed& b) { return a.at.start < b.at.start; });
    std::stable_sort(missing.begin(), missing.end(), [](const Placed& a, const Placed& b) {
        return std::tie(a.record.createdAt, a.record.id) < std::tie(b.record.createdAt, b.record.id);
    });
    QVariantList out;
    for (const auto& p : found) out << rowFor(p.record, true, p.at.start, p.at.end);
    for (const auto& p : missing) out << rowFor(p.record, false, p.record.start, p.record.end);
    return out;
}

QVariantMap AppController::addHighlight(const QVariant& articleIdValue, const QString& text, int start, int end) {
    const auto refused = [](const QString& error) { return QVariantMap{{"id", 0}, {"error", error}}; };
    const auto articleId = articleIdValue.toLongLong();
    if (m_store.publishingImport()) return refused(kImporting);
    const auto article = m_store.article(articleId);
    const auto feed = article ? m_store.feed(article->feedId) : std::nullopt;
    const auto account = feed ? m_store.account(feed->accountId) : std::nullopt;
    if (!account || account->kind != "readlater") return refused(kSavedOnly);
    // The selection's own edges are trimmed: a highlight starts and ends with text.
    qsizetype from = std::clamp<qsizetype>(start, 0, text.size()), to = std::clamp<qsizetype>(end, 0, text.size());
    while (from < to && text[from].isSpace()) ++from;
    while (to > from && text[to - 1].isSpace()) --to;
    if (from >= to) return refused(QStringLiteral("Select the text to highlight first."));
    if (to - from > Store::kMaxHighlightLength)
        return refused(QStringLiteral("Highlights can be at most %1 characters long.").arg(Store::kMaxHighlightLength));
    // Half a surrogate pair cannot be stored as text: it would come back as another character.
    if (text[from].isLowSurrogate() || text[to - 1].isHighSurrogate())
        return refused(QStringLiteral("Select whole characters to highlight."));
    const QString hash = highlightTextHash(text);
    const auto placed = place(m_store, articleId, text, hash);
    if (!placed) return refused(QStringLiteral("Could not save the highlight."));
    for (const auto& p : *placed)
        if (p.at.placed && p.at.start < to && from < p.at.end)
            return refused(QStringLiteral("That text overlaps a highlight. Remove that highlight first (Shift+H)."));
    auto anchor = highlightAnchor(text, from, to, hash);
    anchor.articleId = articleId;
    const auto id = m_store.addHighlight(anchor, QDateTime::currentSecsSinceEpoch());
    if (!id) return refused(QStringLiteral("Could not save the highlight."));
    return {{"id", itemKey(id)}, {"error", QString()}};
}

QString AppController::setHighlightNote(const QVariant& highlightId, const QString& note, const QString& shown) {
    if (m_store.publishingImport()) return kImporting;
    const QString text = note.trimmed();
    if (text.size() > Store::kMaxNoteLength) return QStringLiteral("Notes can be at most %1 characters long.").arg(Store::kMaxNoteLength);
    bool changed = false;
    if (m_store.setHighlightNote(highlightId.toLongLong(), text, QDateTime::currentSecsSinceEpoch(), shown, &changed)) return {};
    return changed ? kNoteChanged : QStringLiteral("Could not save the note.");
}

QString AppController::removeHighlight(const QVariant& highlightId, const QString& shown) {
    if (m_store.publishingImport()) return kImporting;
    bool changed = false;
    if (m_store.removeHighlight(highlightId.toLongLong(), shown, &changed)) return {};
    return changed ? kNoteChanged : QStringLiteral("Could not remove the highlight.");
}
