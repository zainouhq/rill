#pragma once
#include <QHash>
#include <QList>
#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <optional>

namespace rill {

// A user rule for articles that match its pattern in any of the chosen fields.
// It either hides them, or acts once on those that arrive after it was made.
// Plain patterns match whole words or phrases; both kinds of pattern ignore
// case unless a regular expression turns that off with (?-i).
struct FilterRule {
    enum class Kind { Hide, Act };
    qint64 id = 0;
    QString pattern;                        // may be empty for an acting rule limited to a feed or folder
    bool regex = false;
    bool title = true, summary = true;
    bool author = false, text = false, link = false;
    bool enabled = true;
    Kind kind = Kind::Hide;
    bool markRead = false, star = false, saveLater = false, notify = false;    // what an acting rule does
    // The account, folder with its subfolders, or feed the rule is limited to. At most one is set.
    qint64 accountId = 0, folderId = 0, feedId = 0;
    bool limited() const { return accountId || folderId || feedId; }
    bool operator==(const FilterRule&) const = default;
};

// What a rule sees of an article. The text is what the feed sent, without markup.
struct FilterInput {
    QString title = {}, summary = {}, author = {}, text = {}, link = {};
    qint64 feedId = 0;
};

class ContentFilter {
public:
    static constexpr int kMaxPatternLength = 200;
    // Only the start of a field is examined: summaries are already short, and
    // this bounds the work for an unusually long title.
    static constexpr int kMaxFieldLength = 2000;
    // The same for an article's text. docs/filter-rules.md records what it costs.
    static constexpr int kMaxTextLength = 10000;

    struct RuleStats {
        int evaluations = 0;
        qint64 nanos = 0, worstNanos = 0;
    };
    using Stats = QHash<qint64, RuleStats>;

    // Why the rule cannot be enabled, or an empty string. Checks syntax,
    // patterns that would hide everything and patterns too costly to run on
    // every article. Disabled rules are validated the same way.
    static QString validate(const FilterRule& rule);
    // The matcher for a rule, without validation. Every match has a bounded
    // amount of backtracking.
    static QRegularExpression compile(const FilterRule& rule);

    ContentFilter() = default;
    // Keeps enabled rules that pass validate()'s checks other than timing, in
    // the given order. Every match stays bounded by the backtracking limit.
    explicit ContentFilter(const QList<FilterRule>& rules);

    // Applies a limited rule to these feeds only. Until then it matches nothing.
    void limitTo(qint64 ruleId, const QSet<qint64>& feeds);

    bool isEmpty() const { return m_rules.isEmpty(); }
    // Which fields beyond title and summary any rule looks at. The others need not be loaded.
    struct Reads { bool author = false, text = false, link = false; };
    Reads reads() const;
    // The first rule that matches, and all of them.
    std::optional<qint64> matchingRule(const FilterInput& article, Stats* stats = nullptr) const;
    QList<qint64> matchingRules(const FilterInput& article) const;

private:
    struct Compiled {
        qint64 id;
        QRegularExpression expression;
        bool any;                             // an empty pattern: everything in its feeds
        bool title, summary, author, text, link;
        std::optional<QSet<qint64>> feeds;    // unset: everywhere
        bool matches(const FilterInput& article) const;
    };
    QList<Compiled> m_rules;
};

}
