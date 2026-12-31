#include "ContentFilter.h"
#include <QElapsedTimer>
#include <QSet>
#include <algorithm>
#include <limits>

namespace rill {

namespace {

// PCRE2 lets a pattern lower, never raise, its backtracking limit. A match
// that reaches it fails instead of running on, after well under a millisecond.
constexpr int kMatchLimit = 200000;
// A bound this large backtracks like an unbounded repeat.
constexpr int kLargeBound = 100;
constexpr int kProbeLength = 300;

QString limited(const QString& body, int matchLimit) {
    return QStringLiteral("(*LIMIT_MATCH=%1)(*LIMIT_DEPTH=2000)").arg(matchLimit) + body;
}

constexpr auto kOptions = QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption
    | QRegularExpression::DontCaptureOption;

QString backReference() { return QStringLiteral("Back-references aren't supported in rules."); }
QString recursion() { return QStringLiteral("Recursion and subroutine calls aren't supported in rules."); }
QString nested() {
    return QStringLiteral("Nested repetition such as (a+)+ is too slow to run on every article. Repeat the inner part only once.");
}

bool isWordChar(QChar c) { return c.isLetterOrNumber() || c.isMark() || c == u'_'; }

struct Quantifier { bool present = false, multiple = false, unbounded = false; };

// Reads a quantifier at `i`, including a lazy or possessive suffix. A brace
// that does not form a valid quantifier is a literal, as in PCRE2.
Quantifier readQuantifier(const QString& p, qsizetype& i) {
    Quantifier q;
    if (i >= p.size()) return q;
    const QChar c = p[i];
    if (c == u'*' || c == u'+') {
        q = {true, true, true};
        ++i;
    } else if (c == u'?') {
        q = {true, false, false};
        ++i;
    } else if (c == u'{') {
        static const QRegularExpression brace(QStringLiteral("^\\{\\s*(\\d*)\\s*(,\\s*(\\d*)\\s*)?\\}"));
        const auto m = brace.matchView(QStringView(p).mid(i));
        if (!m.hasMatch() || (m.capturedView(1).isEmpty() && (!m.hasCaptured(2) || m.capturedView(3).isEmpty())))
            return q;
        const bool comma = m.hasCaptured(2);
        const auto upper = comma ? m.capturedView(3) : m.capturedView(1);
        const qint64 max = upper.isEmpty() ? -1 : upper.toLongLong();
        q.present = true;
        q.unbounded = max < 0 || max > kLargeBound;
        q.multiple = q.unbounded || max > 1;
        i += m.capturedLength(0);
    }
    if (q.present && i < p.size() && (p[i] == u'?' || p[i] == u'+')) ++i;
    return q;
}

// Rejects constructs whose cost grows exponentially with the text, and those
// whose meaning depends on more than the text at one position.
QString structureError(const QString& p) {
    // One entry per open group: whether anything inside repeats without bound.
    QList<bool> groups{false};
    qsizetype i = 0;
    const auto repeatAtom = [&](bool innerUnbounded) -> QString {
        const auto q = readQuantifier(p, i);
        if (innerUnbounded && q.multiple) return nested();
        if (innerUnbounded || q.unbounded) groups.last() = true;
        return {};
    };
    while (i < p.size()) {
        const QChar c = p[i];
        if (c == u'\\') {
            const QChar d = i + 1 < p.size() ? p[i + 1] : QChar();
            if ((d.isDigit() && d != u'0') || d == u'k' || d == u'g') return backReference();
            if (d == u'Q') {
                const auto end = p.indexOf(QStringLiteral("\\E"), i + 2);
                i = end < 0 ? p.size() : end + 2;
                continue;   // a quantifier after \E applies only to the last literal
            }
            i += 2;
            if (i < p.size() && p[i] == u'{' && QStringLiteral("pPxoN").contains(d)) {
                const auto end = p.indexOf(u'}', i);
                i = end < 0 ? p.size() : end + 1;
            }
            if (const auto error = repeatAtom(false); !error.isEmpty()) return error;
            continue;
        }
        if (c == u'[') {
            qsizetype j = i + 1;
            if (j < p.size() && p[j] == u'^') ++j;
            if (j < p.size() && p[j] == u']') ++j;
            while (j < p.size() && p[j] != u']') {
                if (p[j] == u'\\') j += 2;
                else if (p[j] == u'[' && j + 1 < p.size() && p[j + 1] == u':') {
                    const auto end = p.indexOf(QStringLiteral(":]"), j + 2);
                    j = end < 0 ? p.size() : end + 2;
                } else ++j;
            }
            i = j + 1;
            if (const auto error = repeatAtom(false); !error.isEmpty()) return error;
            continue;
        }
        if (c == u'(') {
            const QStringView rest = QStringView(p).mid(i + 1);
            if (rest.startsWith(u'*')) return QStringLiteral("Pattern control verbs such as (*FAIL) aren't supported in rules.");
            if (rest.startsWith(u'?')) {
                const QStringView after = rest.mid(1);
                if (after.startsWith(u'C')) return QStringLiteral("Callouts aren't supported in rules.");
                if (after.startsWith(u'R') || after.startsWith(u'&') || after.startsWith(u"P>")
                    || (!after.isEmpty() && (after[0].isDigit() || ((after[0] == u'+' || after[0] == u'-') && after.size() > 1 && after[1].isDigit()))))
                    return recursion();
                if (after.startsWith(u"P=")) return backReference();
                qsizetype j = i + 2;
                if (after.startsWith(u"<=") || after.startsWith(u"<!")) j += 2;
                else if (after.startsWith(u'<') || after.startsWith(u'\'') || after.startsWith(u"P<")) {
                    const auto end = p.indexOf(after.startsWith(u'\'') ? u'\'' : u'>', j + (after.startsWith(u'\'') ? 1 : 0) + 1);
                    if (end < 0) return {};   // the compiler reports the syntax error
                    j = end + 1;
                } else if (!after.isEmpty() && QStringLiteral(":=!>|").contains(after[0])) ++j;
                else {
                    // Inline options, alone (?i) or scoping a group (?i:...).
                    while (j < p.size() && (p[j].isLetter() || p[j] == u'-' || p[j] == u'^')) ++j;
                    if (j < p.size() && p[j] == u')') { i = j + 1; continue; }
                    ++j;
                }
                i = j;
            } else ++i;
            groups.append(false);
            continue;
        }
        if (c == u')') {
            ++i;
            if (groups.size() < 2) continue;   // the compiler reports the syntax error
            const bool inner = groups.takeLast();
            if (const auto error = repeatAtom(inner); !error.isEmpty()) return error;
            continue;
        }
        ++i;
        if (c == u'|' || c == u'^' || c == u'$') continue;
        if (const auto error = repeatAtom(false); !error.isEmpty()) return error;
    }
    return {};
}

// Strings made of the pattern's own characters make an ambiguous pattern
// backtrack. Each ends in a character no ordinary rule expects.
QStringList probes(const QString& pattern) {
    QSet<QChar> seen;
    QString chars = QStringLiteral("a1 ");
    for (const QChar c : pattern) {
        const QChar lower = c.toLower();
        if ((lower.isLetterOrNumber() || lower == u'_') && !seen.contains(lower) && chars.size() < 12) {
            seen.insert(lower);
            chars += lower;
        }
    }
    QStringList out;
    for (const QChar c : chars) out << QString(kProbeLength, c) + QChar(0x1);
    out << QStringLiteral("ab ").repeated(kProbeLength / 3) + QChar(0x1);
    return out;
}

// Everything validate() checks except timing, which depends on machine load.
QString checkStructure(const FilterRule& rule) {
    const auto pattern = rule.regex ? rule.pattern : rule.pattern.simplified();
    const bool acts = rule.kind == FilterRule::Kind::Act;
    if (acts && !rule.markRead && !rule.star && !rule.saveLater && !rule.notify) return QStringLiteral("Choose what the rule does with new articles.");
    if (!rule.title && !rule.summary && !rule.author && !rule.text && !rule.link)
        return QStringLiteral("Choose at least one part of the article to match.");
    if (pattern.trimmed().isEmpty()) {
        // Everything new in one feed or folder. Elsewhere that would be a mistake.
        if (acts && (rule.feedId || rule.folderId)) return {};
        return QStringLiteral("Enter a word, phrase or regular expression. Only a rule that acts on new articles in one folder or feed can go without one.");
    }
    if (pattern.size() > ContentFilter::kMaxPatternLength)
        return QStringLiteral("Use at most %1 characters.").arg(ContentFilter::kMaxPatternLength);
    if (rule.regex) {
        const QRegularExpression syntax(pattern);
        if (!syntax.isValid())
            return QStringLiteral("Invalid regular expression at character %1: %2")
                .arg(syntax.patternErrorOffset() + 1).arg(syntax.errorString());
        if (const auto error = structureError(pattern); !error.isEmpty()) return error;
    }
    const auto expression = ContentFilter::compile(rule);
    if (!expression.isValid()) return QStringLiteral("Invalid regular expression: %1").arg(expression.errorString());
    if (expression.match(QString()).hasMatch())
        return acts ? QStringLiteral("This pattern matches empty text, so it would match every article.")
                    : QStringLiteral("This pattern matches empty text, so it would hide every article.");
    return {};
}

}

QString ContentFilter::validate(const FilterRule& rule) {
    if (auto error = checkStructure(rule); !error.isEmpty() || !rule.regex || rule.pattern.trimmed().isEmpty()) return error;
    const auto pattern = rule.pattern;
    const auto expression = compile(rule);
    // Qt reports a match that hit the backtracking limit as no match. Time
    // each probe under two limits instead: an ordinary pattern stops long
    // before either, while one that runs until stopped takes about four
    // times longer under the larger limit, on any machine. The fastest of
    // three runs ignores a thread that was paused once.
    QRegularExpression wider(limited(pattern, kMatchLimit * 4), kOptions);
    wider.optimize();
    (void)expression.match(QStringLiteral("x"));   // compile both before timing
    (void)wider.match(QStringLiteral("x"));
    QElapsedTimer timer;
    for (const auto& text : probes(pattern)) {
        qint64 narrowNanos = std::numeric_limits<qint64>::max(), wideNanos = narrowNanos;
        for (int round = 0; round < 3; ++round) {
            timer.start();
            (void)expression.match(text);
            narrowNanos = std::min(narrowNanos, timer.nsecsElapsed());
            timer.start();
            (void)wider.match(text);
            wideNanos = std::min(wideNanos, timer.nsecsElapsed());
        }
        if (wideNanos > 100'000 && wideNanos > 2 * narrowNanos)
            return QStringLiteral("This pattern is too slow to run on every article. Simplify repeated or alternative parts.");
    }
    return {};
}

QRegularExpression ContentFilter::compile(const FilterRule& rule) {
    QString body;
    if (rule.regex) {
        body = rule.pattern;
    } else {
        const auto words = rule.pattern.simplified();
        QStringList parts;
        for (const auto& word : words.split(u' ', Qt::SkipEmptyParts)) parts << QRegularExpression::escape(word);
        body = parts.join(QStringLiteral("\\s+"));
        // A word edge needs a boundary; a symbol such as + in C++ does not.
        if (!words.isEmpty() && isWordChar(words.front())) body.prepend(QStringLiteral("(?<![\\w\\p{M}])"));
        if (!words.isEmpty() && isWordChar(words.back())) body.append(QStringLiteral("(?![\\w\\p{M}])"));
    }
    QRegularExpression expression(limited(body, kMatchLimit), kOptions);
    expression.optimize();
    return expression;
}

ContentFilter::ContentFilter(const QList<FilterRule>& rules) {
    for (const auto& rule : rules) {
        // Stored rules passed validate() when saved. Its timing probe could drop
        // one under load, so only the deterministic checks apply here.
        if (!rule.enabled || !checkStructure(rule).isEmpty()) continue;
        const bool any = rule.pattern.trimmed().isEmpty();
        m_rules.append({rule.id, any ? QRegularExpression() : compile(rule), any, rule.title, rule.summary, rule.author,
                        rule.text, rule.link, rule.limited() ? std::optional(QSet<qint64>{}) : std::nullopt});
    }
}

void ContentFilter::limitTo(qint64 ruleId, const QSet<qint64>& feeds) {
    for (auto& rule : m_rules)
        if (rule.id == ruleId) rule.feeds = feeds;
}

ContentFilter::Reads ContentFilter::reads() const {
    Reads reads;
    for (const auto& rule : m_rules) {
        if (rule.any) continue;
        reads.author |= rule.author;
        reads.text |= rule.text;
        reads.link |= rule.link;
    }
    return reads;
}

bool ContentFilter::Compiled::matches(const FilterInput& article) const {
    const auto found = [this](bool chosen, const QString& field, int length = kMaxFieldLength) {
        if (!chosen) return false;
        auto start = QStringView(field).left(length);
        // Nothing matches a text that ends in half a character.
        if (!start.isEmpty() && start.back().isHighSurrogate()) start.chop(1);
        return expression.matchView(start).hasMatch();
    };
    return any || found(title, article.title) || found(summary, article.summary) || found(author, article.author)
        || found(link, article.link) || found(text, article.text, kMaxTextLength);
}

std::optional<qint64> ContentFilter::matchingRule(const FilterInput& article, Stats* stats) const {
    QElapsedTimer timer;
    std::optional<qint64> first;
    for (const auto& rule : m_rules) {
        if (rule.feeds && !rule.feeds->contains(article.feedId)) continue;
        if (stats) timer.start();
        const bool hit = rule.matches(article);
        if (stats) {
            auto& entry = (*stats)[rule.id];
            const auto spent = timer.nsecsElapsed();
            ++entry.evaluations;
            entry.nanos += spent;
            entry.worstNanos = std::max(entry.worstNanos, spent);
        }
        if (hit && !first) first = rule.id;
        // Time the other rules too: one that matches first must not cover for a slow one.
        if (first && !stats) break;
    }
    return first;
}

QList<qint64> ContentFilter::matchingRules(const FilterInput& article) const {
    QList<qint64> ids;
    for (const auto& rule : m_rules)
        if ((!rule.feeds || rule.feeds->contains(article.feedId)) && rule.matches(article)) ids << rule.id;
    return ids;
}

}
