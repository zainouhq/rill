#pragma once
#include <QByteArray>
#include <QString>
#include <QList>

namespace rill::HtmlText {
struct Link { QString rel, type, href, title; };
struct DocumentLinks { QString baseHref; QList<Link> links; };
QString decode(const QByteArray& bytes, const QByteArray& charset);
// Inspect link elements without loading a page or executing its scripts.
DocumentLinks links(const QString& html);
// Strips tags and comments, drops <script>/<style> content, decodes HTML
// entities and collapses whitespace. Block-level tags and <br> become single spaces.
QString toPlainText(const QString& html);
// toPlainText for RSS titles, which are plain text that may carry HTML: only
// tags with a known HTML element name are stripped, so "vector<T>" survives.
QString titleText(const QString& html);
// Plain text truncated at a word boundary to at most maxChars characters,
// with a trailing U+2026 when truncated.
QString summary(const QString& html, int maxChars = 300);
// Replacement text for a named HTML character reference ("eacute" -> "é"),
// or a null string when the name is unknown.
QString entity(const QString& name);
}
