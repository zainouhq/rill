#include "ArticleDocument.h"
#include <QRegularExpression>
#include <cmath>

namespace rill {

QString articleCss(const ThemeProvider& theme, const ArticleDocumentOptions& opt) {
    const QString font = opt.readingFont.isEmpty() ? theme.readingFontFamily() : opt.readingFont;
    const QString bg = theme.background().name();
    const QString fg = theme.foreground().name();
    const QString bright = theme.brightForeground().name();
    const QString light = theme.lightForeground().name();
    const QString dark = theme.darkForeground().name();
    const QString accent = theme.accent().name();
    const QString codeBg = theme.darkBackground().name();
    const QString muted = theme.muted().name();
    const QString mono = theme.fontFamily();
    return QStringLiteral(R"CSS(
html { background: %1; color: %2; }
body { margin: 0; padding: 32px 24px 64px; font-family: "%3", sans-serif; font-size: %4px; line-height: 1.6; }
.rill-body { max-width: 680px; margin: 0 auto; }
h1, h2, h3, h4, h5, h6 { color: %5; line-height: 1.25; font-weight: 700; }
a { color: %6; text-decoration: none; border-bottom: 1px solid %6; }
a:hover { border-bottom-width: 2px; }
p, li { color: %2; }
img, video, iframe, figure { max-width: 100%; height: auto; }
figure { margin: 1.5em 0; }
figcaption, .byline, small { color: %7; font-size: 0.9em; }
pre, code { font-family: "%8", monospace; background: %9; font-size: 0.9em; }
pre { padding: 12px 14px; overflow-x: auto; }
code { padding: 1px 4px; }
blockquote { margin: 1.5em 0; padding: 0 0 0 16px; border-left: 2px solid %10; color: %11; }
hr { border: 0; border-top: 1px solid %10; }
table { border-collapse: collapse; width: 100%; }
td, th { border: 1px solid %10; padding: 6px 8px; text-align: left; }
b.rb { font-weight: 700; }
* { border-radius: 0 !important; box-shadow: none !important; }
)CSS").arg(bg, fg, font, QString::number(opt.fontSize), bright, accent, dark, mono, codeBg, muted).arg(light);
}

QString bionicHtml(const QString& html) {
    static const QRegularExpression token(
        "(<(?:pre|code|script|style)\\b[^>]*>.*?</(?:pre|code|script|style)\\s*>)|(<[^>]+>)|(&[#a-zA-Z0-9]+;)|([\\p{L}]+)",
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption | QRegularExpression::UseUnicodePropertiesOption);
    QString out;
    out.reserve(html.size() + html.size() / 4);
    int last = 0;
    auto it = token.globalMatch(html);
    while (it.hasNext()) {
        const auto m = it.next();
        out += html.mid(last, m.capturedStart() - last);
        last = m.capturedEnd();
        const QString word = m.captured(4);
        if (word.isEmpty() || word.size() < 3) { out += m.captured(0); continue; }
        const int bold = int(std::ceil(word.size() * 0.4));
        out += "<b class=\"rb\">" + word.left(bold) + "</b>" + word.mid(bold);
    }
    out += html.mid(last);
    return out;
}

QString articleDocument(const QString& bodyHtml, const QUrl& baseUrl, const ThemeProvider& theme, const ArticleDocumentOptions& opt) {
    const QString body = opt.bionic ? bionicHtml(bodyHtml) : bodyHtml;
    QString base;
    if (baseUrl.isValid() && !baseUrl.isEmpty()) base = "<base href=\"" + baseUrl.toString(QUrl::FullyEncoded).toHtmlEscaped() + "\">";
    // Page scripts are blocked by CSP; the reader's own script runs from the ApplicationWorld via
    // WebEngineScript, which page-level CSP does not govern.
    return QStringLiteral("<!doctype html><html><head><meta charset=\"utf-8\">"
                          "<meta http-equiv=\"Content-Security-Policy\" content=\"script-src 'none'\">"
                          "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">%1<style>%2</style></head>"
                          "<body><div class=\"rill-body\">%3</div></body></html>")
        .arg(base, articleCss(theme, opt), body);
}

}
