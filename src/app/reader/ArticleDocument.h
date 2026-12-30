#pragma once
#include <QList>
#include <QStringList>
#include <QString>
#include <QUrl>
#include <functional>
#include "theme/ThemeProvider.h"
#include "Types.h"

namespace rill {

// Column widths besides a number of characters per line (`ch`).
inline constexpr int kMeasureClassic = 0;    // Rill's original 680 px column, the default
inline constexpr int kMeasureFluid = -1;     // as wide as the pane

struct ArticleDocumentOptions {
    QString readingFont;                // optional family ahead of the preset
    bool editorial = true;              // system serif, or classic system sans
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
// Whether the HTML has text of its own. What it holds for browsers without frames or scripts is never shown.
bool showsText(const QString& html);
// The address to load an article's document under. It is the article's own, whose links the document's <base>
// resolves in any case, except for a YouTube video: YouTube refuses to play one in a page of its own site, and
// wants to be told which application shows it.
QUrl documentUrl(const QUrl& baseUrl);
// An article that links to a YouTube video starts with its player, in place of every frame the body has: one could
// show the video again, or start it by itself. Without remote images it does so only once they are allowed for
// this article.
QString articleDocument(const QString& bodyHtml, const QUrl& baseUrl, const ThemeProvider& theme, const ArticleDocumentOptions& opt);

// ---- highlights ----------------------------------------------------------------------------
// A highlight is anchored to the article's normalized text, which highlightScript() reads from the
// shown document: the text of the article body, outside non-prose elements (script, style, SVG,
// MathML, form controls, embeds), with a space at each block boundary and every run of
// whitespace folded to one space. Bionic Reading's markup and the reading typography do not
// change it. Offsets count UTF-16 code units.
inline constexpr int kHighlightContext = 32;          // characters of context kept on each side
inline constexpr int kHighlightMaxContext = 512;      // ... and the most kept, for a passage repeated word for word
inline constexpr int kHighlightMinContext = 12;       // the least context that must still match after the text changed
QString highlightTextHash(const QString& text);
// The context before `start` and after `end`, never half a surrogate pair.
QString highlightPrefix(const QString& text, qsizetype start, qsizetype reach = kHighlightContext);
QString highlightSuffix(const QString& text, qsizetype end, qsizetype reach = kHighlightContext);

// Where a stored highlight goes in `text` (whose hash is `textHash`). In the text it was placed in,
// at its offsets. In other text, at the one occurrence of its quote whose surrounding text best
// matches its context: the only occurrence that keeps all of its context, or else the only one
// that keeps at least half of it, if that one also keeps kHighlightMinContext characters on each
// side (or all that side had; next to a side with less than that, three quarters of the other).
// So neither a short quote such as "Yes." in another exchange, nor a sentence repeated elsewhere
// with the same words after it, takes the note when its own place is gone or changed. `moved` then says the new offsets and hash should
// be stored. Otherwise it is not placed: the caller lists it as unmatched and keeps it.
struct HighlightPlacement {
    bool placed = false;
    bool moved = false;
    qsizetype start = 0, end = 0;
    qsizetype score = 0;                 // context kept, for a moved placement
};
HighlightPlacement placeHighlight(const QString& text, const QString& textHash, const HighlightRecord& highlight);
// Every highlight of an article placed in `text`, in the given order. Two highlights never share
// text: a moved one that would overlap one placed at its own offsets, or one that kept more of its
// context, is not placed; two moved ones that overlap with the same score are both left unplaced.
QList<HighlightPlacement> placeHighlights(const QString& text, const QString& textHash, const QList<HighlightRecord>& highlights);
// The anchor for a highlight of text[start, end); `textHash` is the text's highlightTextHash(), if known.
// Its context is kHighlightContext characters on each side, or more, up to kHighlightMaxContext,
// while the quote with that context still occurs elsewhere in the text: so a later text that lost
// this passage but kept a word-for-word repeat of it does not give the repeat the note. Such an
// anchor moves only to a place that kept all of its context.
HighlightRecord highlightAnchor(const QString& text, qsizetype start, qsizetype end, const QString& textHash = {});

// The ApplicationWorld script that reads, places and finds highlights in the shown document: it
// defines window.rillHighlights once per document (see ArticleView.qml).
QString highlightScript();

}
