#pragma once
#include <QString>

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
    QString match(const QSqlDatabase& db) const;

    SearchQuery resolved(const QSqlDatabase& db) const;

private:
    QString m_text;
    SearchMode m_mode = SearchMode::Expanded;
    QString m_expression;
};

}
