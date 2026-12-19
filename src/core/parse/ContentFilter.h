#pragma once
#include <QHash>
#include <QList>
#include <QRegularExpression>
#include <QString>
#include <optional>

namespace rill {

// A user rule that hides articles whose title or summary matches. Plain
// patterns match whole words or phrases; both kinds ignore case unless a
// regular expression turns that off with (?-i).
struct FilterRule {
    qint64 id = 0;
    QString pattern;
    bool regex = false;
    bool title = true, summary = true;
    bool enabled = true;
    bool operator==(const FilterRule&) const = default;
};

class ContentFilter {
public:
    static constexpr int kMaxPatternLength = 200;
    // Only the start of a field is examined: summaries are already short, and
    // this bounds the work for an unusually long title.
    static constexpr int kMaxFieldLength = 2000;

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

    bool isEmpty() const { return m_rules.isEmpty(); }
    // The first rule that hides an article with this title and summary.
    std::optional<qint64> matchingRule(const QString& title, const QString& summary, Stats* stats = nullptr) const;

private:
    struct Compiled {
        qint64 id;
        QRegularExpression expression;
        bool title, summary;
    };
    QList<Compiled> m_rules;
};

}
