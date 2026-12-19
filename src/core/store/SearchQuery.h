#pragma once
#include "Types.h"
#include <QVariant>
#include <optional>

class QSqlDatabase;

namespace rill {

enum class SearchMode { Expanded, Exact };

// Plain text, never raw MATCH syntax. A blank query lists the selected view.
class SearchQuery {
public:
    SearchQuery() = default;
    SearchQuery(const QString& text, SearchMode mode = SearchMode::Expanded) : m_text(text), m_mode(mode) {}
    SearchQuery(const char* text) : m_text(QString::fromUtf8(text)) {}

    const QString& text() const { return m_text; }
    SearchMode mode() const { return m_mode; }
    bool isEmpty() const { return m_text.trimmed().isEmpty(); }
    bool operator==(const SearchQuery&) const = default;
    // Without a published first page, read actions must fail closed until retry.
    SearchQuery failedFor(const ViewSelector& view) const {
        SearchQuery failed(m_text, m_mode);
        failed.m_resolvedView = view;
        return failed;
    }

private:
    friend class Store;
    // The predicate and bindings come only from Store, never from search text.
    std::optional<QString> match(const QSqlDatabase& db, const QString& where, const QVariantList& binds) const;

    QString m_text;
    SearchMode m_mode = SearchMode::Expanded;
    std::optional<ViewSelector> m_resolvedView;
    std::optional<QString> m_expression;
};

// The FROM clause joining an FTS MATCH string to its articles.
QString searchSource(const QString& match);

}
