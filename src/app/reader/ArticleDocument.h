#pragma once
#include <QString>
#include <QUrl>
#include "theme/ThemeProvider.h"

namespace rill {

// Column widths besides a number of characters per line (`ch`).
inline constexpr int kMeasureClassic = 0;    // Rill's original 680 px column, the default
inline constexpr int kMeasureFluid = -1;     // as wide as the pane

struct ArticleDocumentOptions {
    QString readingFont;   // empty → theme.readingFontFamily()
    int fontSize = 17;
    int lineHeight = 160;                // percent of the font size
    int measure = kMeasureClassic;       // characters per line, or kMeasureClassic / kMeasureFluid
    bool bionic = false;
    bool remoteImages = true;
    bool loadImagesOnce = false;
};

QString articleCss(const ThemeProvider& theme, const ArticleDocumentOptions& opt);
QString bionicHtml(const QString& html);
QString articleDocument(const QString& bodyHtml, const QUrl& baseUrl, const ThemeProvider& theme, const ArticleDocumentOptions& opt);

}
