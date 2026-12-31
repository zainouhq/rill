#pragma once
#include <QByteArray>
#include <QString>
#include <functional>
#include <optional>

namespace rill::HtmlText {

// The title of an article that came without one.
inline const QString kUntitled = QStringLiteral("(untitled)");

struct Link { QString rel, type, href, title, sizes; };
using LinkVisitor = std::function<bool(const Link&)>;
// Decode a named HTTP or XML charset, leaving unknown encodings to the caller.
std::optional<QString> decodeCharset(const QByteArray& bytes, const QByteArray& charset);
QString decode(const QByteArray& bytes, const QByteArray& charset);
// The encoding named by an XML declaration, or empty.
QByteArray xmlEncoding(const QByteArray& xml);
// Decode XML in an encoding that Qt, and so QXmlStreamReader, doesn't know. The reader handles and checks the rest.
std::optional<QString> decodeXml(const QByteArray& xml, const QByteArray& encoding);
// Inspect link elements without loading a page or executing its scripts.
QString baseHref(const QString& html);
// Return false from the visitor to stop scanning without retaining the rest of the page's links.
void visitLinks(const QString& html, const LinkVisitor& visit);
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
// Escapes plain text and keeps its line breaks.
QString textToHtml(const QString& text);
// The same, with the web addresses in it as links.
QString linkedTextToHtml(const QString& text);
}
