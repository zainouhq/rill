#pragma once
#include <QString>
#include <QUrl>
#include "theme/ThemeProvider.h"

namespace rill {

struct ArticleDocumentOptions {
    QString readingFont;   // empty → theme.readingFontFamily()
    int fontSize = 17;
    bool bionic = false;
    bool remoteImages = true;
    bool loadImagesOnce = false;
};

QString articleCss(const ThemeProvider& theme, const ArticleDocumentOptions& opt);
QString bionicHtml(const QString& html);
QString articleDocument(const QString& bodyHtml, const QUrl& baseUrl, const ThemeProvider& theme, const ArticleDocumentOptions& opt);

}
