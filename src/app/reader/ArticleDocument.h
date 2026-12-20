#pragma once
#include <QList>
#include <QStringList>
#include <QString>
#include <QUrl>
#include <functional>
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
    // A saved page's stored images (OfflineImageCache): the local address of the copy of an image,
    // or empty to leave its <img> as it is. Used only while remote images load automatically.
    std::function<QString(const QUrl&)> localImage;
    // When set, receives each local address the document shows, once: the copies it may load.
    QStringList* shownCopies = nullptr;
};

// An http(s) address without credentials or fragment, with its default port and dot segments
// removed: the key the stored copy of an image goes by. Empty for anything else.
QUrl normalizedImageUrl(const QUrl& url);
// The image each <img> shows from a stored copy: its src when that is a web address, otherwise its
// largest srcset candidate. Normalized, each once, in document order. articleDocument() replaces
// exactly these addresses when localImage has a copy, so the two always agree.
QList<QUrl> documentImages(const QString& bodyHtml, const QUrl& baseUrl);

QString articleCss(const ThemeProvider& theme, const ArticleDocumentOptions& opt);
QString bionicHtml(const QString& html);
QString articleDocument(const QString& bodyHtml, const QUrl& baseUrl, const ThemeProvider& theme, const ArticleDocumentOptions& opt);

}
