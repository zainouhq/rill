#include "AppController.h"

using namespace rill;

// Read Later tags. Every write is one Store transaction; the sidebar rebuilds on tagsChanged and
// lists reload on articlesChanged. While an import holds the writer, writes are refused, not queued:
// the editor shows the refusal and nothing it lists goes stale.

namespace {
const QString kImporting = QStringLiteral("Wait for the import to finish, then try again.");

QVariantMap changeMap(const TagChange& change) {
    QVariantMap out{{"id", itemKey(change.id)}, {"error", change.error}};
    if (change.conflictId) {
        out.insert("conflictId", itemKey(change.conflictId));
        out.insert("conflictLabel", change.conflictLabel);
    }
    return out;
}

QVariantMap refused(const QString& error) { return {{"id", 0}, {"error", error}}; }
}

QVariantList AppController::tags() {
    QVariantList out;
    for (const auto& tag : m_store.tags().value_or(QList<TagRecord>()))
        out << QVariantMap{{"id", itemKey(tag.id)}, {"label", tag.label}, {"items", tag.items}};
    return out;
}

QVariantList AppController::articleTags(const QVariant& articleId) {
    QVariantList out;
    for (const auto& tag : m_store.articleTags(articleId.toLongLong()).value_or(QList<TagRecord>()))
        out << QVariantMap{{"id", itemKey(tag.id)}, {"label", tag.label}};
    return out;
}

QVariantMap AppController::tagDetails(const QVariant& tagId) {
    const auto id = tagId.toLongLong();
    for (const auto& tag : m_store.tags().value_or(QList<TagRecord>()))
        if (tag.id == id) return {{"id", itemKey(tag.id)}, {"label", tag.label}, {"items", tag.items}};
    return {};
}

QVariantMap AppController::createTag(const QString& label) {
    if (m_store.publishingImport()) return refused(kImporting);
    return changeMap(m_store.createTag(label));
}

QVariantMap AppController::tagArticle(const QVariant& articleId, const QString& label) {
    if (m_store.publishingImport()) return refused(kImporting);
    return changeMap(m_store.tagArticle(articleId.toLongLong(), label));
}

bool AppController::untagArticle(const QVariant& articleId, const QVariant& tagId) {
    if (m_store.publishingImport()) { emit toast(kImporting); return false; }
    return m_store.untagArticle(articleId.toLongLong(), tagId.toLongLong());
}

QVariantMap AppController::renameTag(const QVariant& tagId, const QString& label) {
    if (m_store.publishingImport()) return refused(kImporting);
    return changeMap(m_store.renameTag(tagId.toLongLong(), label));
}

bool AppController::mergeTags(const QVariant& fromId, const QVariant& intoId) {
    if (m_store.publishingImport()) { emit toast(kImporting); return false; }
    const auto from = fromId.toLongLong(), into = intoId.toLongLong();
    // The open tag gives way to the one it joined, not to Read Later.
    m_tagSuccessor = into;
    const bool merged = m_store.mergeTags(from, into);
    m_tagSuccessor = 0;
    return merged;
}

bool AppController::removeTag(const QVariant& tagId) {
    if (m_store.publishingImport()) { emit toast(kImporting); return false; }
    return m_store.removeTag(tagId.toLongLong());
}

// A tag's row went (deleted, merged, or out of the account filter's reach): leave its view.
void AppController::leaveRemovedTag() {
    if (m_view.kind != ViewKind::Tag || m_sidebar.contains(ViewKind::Tag, m_view.id)) return;
    if (m_tagSuccessor && m_sidebar.contains(ViewKind::Tag, m_tagSuccessor)) openView(int(ViewKind::Tag), m_tagSuccessor);
    else openView(int(ViewKind::ReadLater), 0);
}
