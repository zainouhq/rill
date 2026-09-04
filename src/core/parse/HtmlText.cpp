#include "HtmlText.h"
#include <QRegularExpression>
#include <QHash>

namespace rill::HtmlText {

static QString decodeEntities(QString s) {
    static const QHash<QString, QString> named = {
        {"amp", "&"}, {"lt", "<"}, {"gt", ">"}, {"quot", "\""}, {"apos", "'"},
        {"nbsp", " "}, {"ndash", "–"}, {"mdash", "—"}, {"hellip", "…"},
        {"lsquo", "‘"}, {"rsquo", "’"}, {"ldquo", "“"}, {"rdquo", "”"},
        {"copy", "©"}, {"reg", "®"}, {"trade", "™"}, {"euro", "€"},
    };
    static const QRegularExpression re("&(#x[0-9a-fA-F]+|#[0-9]+|[a-zA-Z]+);");
    QString out;
    out.reserve(s.size());
    int last = 0;
    auto it = re.globalMatch(s);
    while (it.hasNext()) {
        const auto m = it.next();
        out += s.mid(last, m.capturedStart() - last);
        const QString body = m.captured(1);
        QString rep = m.captured(0);
        if (body.startsWith("#x", Qt::CaseInsensitive)) {
            bool ok = false;
            const char32_t cp = body.mid(2).toUInt(&ok, 16);
            if (ok) rep = QString::fromUcs4(&cp, 1);
        } else if (body.startsWith('#')) {
            bool ok = false;
            const char32_t cp = body.mid(1).toUInt(&ok, 10);
            if (ok) rep = QString::fromUcs4(&cp, 1);
        } else if (named.contains(body)) {
            rep = named.value(body);
        }
        out += rep;
        last = m.capturedEnd();
    }
    out += s.mid(last);
    return out;
}

QString toPlainText(const QString& html) {
    static const QRegularExpression scriptStyle(
        "<(script|style)\\b[^>]*>.*?</\\1\\s*>",
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression blockTags(
        "</?(p|div|br|li|ul|ol|h[1-6]|tr|td|th|blockquote|pre|section|article|header|footer|figure|figcaption|table)\\b[^>]*>",
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression anyTag("<[^>]+>");
    static const QRegularExpression ws("\\s+");

    QString s = html;
    s.remove(scriptStyle);
    s.replace(blockTags, " ");
    s.remove(anyTag);
    s = decodeEntities(s);
    s.replace(ws, " ");
    return s.trimmed();
}

QString summary(const QString& html, int maxChars) {
    const QString text = toPlainText(html);
    if (text.size() <= maxChars) return text;
    QString cut = text.left(maxChars);
    const int lastSpace = cut.lastIndexOf(' ');
    if (lastSpace > maxChars / 2) cut = cut.left(lastSpace);
    return cut.trimmed() + QStringLiteral("…");
}

}
