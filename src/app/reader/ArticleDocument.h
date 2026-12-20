#pragma once
#include <QString>
#include <QUrl>
#include "theme/ThemeProvider.h"
#include "Types.h"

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

// ---- highlights ----------------------------------------------------------------------------
// A highlight is anchored to the article's normalized text, which highlightScript() reads from the
// shown document: the text of the article body, outside non-prose elements (script, style, SVG,
// MathML, form controls, embeds), with a space at each block boundary and every run of
// whitespace folded to one space. Bionic Reading's markup and the reading typography do not
// change it. Offsets count UTF-16 code units.
inline constexpr int kHighlightContext = 32;          // characters of context kept on each side
inline constexpr int kHighlightMinContext = 12;       // the least context that must still match after the text changed
QString highlightTextHash(const QString& text);
// The context before `start` and after `end`, never half a surrogate pair.
QString highlightPrefix(const QString& text, qsizetype start);
QString highlightSuffix(const QString& text, qsizetype end);

// Where a stored highlight goes in `text` (whose hash is `textHash`). In the text it was placed in,
// at its offsets. In other text, at the one occurrence of its quote whose surrounding text best
// matches its context, if that match is unique and keeps at least half of the stored context, and
// no less than kHighlightMinContext characters (or all the context there was): a short quote such
// as "Yes." found in another exchange is not enough. `moved` then says the anchor should be stored
// again. Otherwise it is not placed: the caller lists it as unmatched and keeps it.
struct HighlightPlacement {
    bool placed = false;
    bool moved = false;
    qsizetype start = 0, end = 0;
};
HighlightPlacement placeHighlight(const QString& text, const QString& textHash, const HighlightRecord& highlight);
// The anchor for a highlight of text[start, end); `textHash` is the text's highlightTextHash(), if known.
HighlightRecord highlightAnchor(const QString& text, qsizetype start, qsizetype end, const QString& textHash = {});

// The ApplicationWorld script that reads, places and finds highlights in the shown document: it
// defines window.rillHighlights once per document (see ArticleView.qml).
QString highlightScript();

}
