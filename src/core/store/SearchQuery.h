#pragma once
#include <QString>

class QSqlDatabase;

namespace rill {

enum class SearchMode { Expanded, Exact };

// Plain text, never raw MATCH syntax. A blank query lists the selected view.
struct SearchQuery {
    SearchQuery() = default;
    SearchQuery(const QString& text, SearchMode mode = SearchMode::Expanded) : text(text), mode(mode) {}
    SearchQuery(const char* text) : text(QString::fromUtf8(text)) {}

    bool isEmpty() const { return text.trimmed().isEmpty(); }
    bool operator==(const SearchQuery&) const = default;
    QString match(const QSqlDatabase& db) const;

    QString text;
    SearchMode mode = SearchMode::Expanded;
};

}
