#pragma once
#include <QString>

namespace rill::HtmlText {
// Strips tags, drops <script>/<style> content, decodes common entities and
// collapses whitespace. Block-level tags and <br> become single spaces.
QString toPlainText(const QString& html);
// Plain text truncated at a word boundary to at most maxChars characters,
// with a trailing U+2026 when truncated.
QString summary(const QString& html, int maxChars = 300);
}
