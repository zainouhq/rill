#include "SearchQuery.h"
#include <QHash>
#include <QRegularExpression>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <algorithm>

namespace rill {
namespace {

QStringList plurals(const QString& word) {
    if (word.endsWith('z') && !word.endsWith("zz")) return {word + "zes", word + "es"};
    if (word.endsWith('o') || word.endsWith("ch")) return {word + 's', word + "es"};
    if (word.endsWith('y') && word.size() > 1 && !QStringLiteral("aeiou").contains(word.at(word.size() - 2)))
        return {word.chopped(1) + "ies"};
    if (word.endsWith('s') || word.endsWith('x') || word.endsWith('z') || word.endsWith("sh"))
        return {word + "es"};
    return {word + 's'};
}

QStringList inflections(const QString& word) {
    auto forms = plurals(word);
    if (word.size() >= 3 && word.endsWith('s')) {
        for (const auto& stem : {word.chopped(1), word.chopped(2), word.chopped(3) + 'y', word.chopped(3)})
            if (stem.size() >= 2 && plurals(stem).contains(word)) forms << stem;
    }
    return forms;
}

// Probe only the one-edit neighbourhood, even in a very large library. The live
// FTS vocabulary sees inserts, replacements and deletes from any connection.
std::optional<QStringList> suggestions(const QSqlDatabase& db, const QString& literal,
                                       const QString& word, int& remaining) {
    QSqlQuery q(db);
    // Let unicode61 judge exact membership before folding for suggestions.
    // Its default accent rules keep some multiply accented letters intact.
    if (!q.prepare("SELECT 1 FROM articles_fts WHERE articles_fts MATCH ? LIMIT 1")) return std::nullopt;
    q.addBindValue('"' + literal + '"');
    if (!q.exec()) return std::nullopt;
    if (q.next()) return QStringList{};
    if (q.lastError().isValid()) return std::nullopt;

    --remaining;
    QStringList candidates;
    for (int i = 0; i <= word.size(); ++i) {
        const auto left = word.left(i);
        const auto right = word.mid(i);
        if (!right.isEmpty()) candidates << left + right.mid(1);
        for (char c = 'a'; c <= 'z'; ++c) {
            candidates << left + c + right;
            if (!right.isEmpty() && right.front() != c) candidates << left + c + right.mid(1);
        }
    }
    // Stay below SQLite's traditional 999-variable limit. At most three
    // batches, ranked together with deterministic ties across pages.
    candidates.removeDuplicates();
    constexpr int batchSize = 900;
    QList<std::pair<qint64, QString>> ranked;
    for (int i = 0; i < candidates.size(); i += batchSize) {
        const auto batch = candidates.mid(i, batchSize);
        const auto sql = QStringLiteral("SELECT doc, term FROM temp.search_terms WHERE term IN (%1) "
                                        "ORDER BY doc DESC, term LIMIT 4");
        const auto statement = sql.arg(QStringList(batch.size(), "?").join(','));
        if (!q.prepare(statement)) {
            // First missing word on this connection creates the transient vocabulary.
            if (!q.exec("CREATE VIRTUAL TABLE temp.search_terms USING fts5vocab(main, articles_fts, 'row')")
                || !q.prepare(statement)) return std::nullopt;
        }
        for (const auto& candidate : batch) q.addBindValue(candidate);
        if (!q.exec()) return std::nullopt;
        while (q.next()) ranked.emplaceBack(-q.value(0).toLongLong(), q.value(1).toString());
        if (q.lastError().isValid()) return std::nullopt;
    }
    std::sort(ranked.begin(), ranked.end());
    QStringList result;
    for (const auto& hit : std::as_const(ranked)) {
        result << hit.second;
        if (result.size() == 4) break;
    }
    return result;
}

}

SearchQuery SearchQuery::resolved(const QSqlDatabase& db) const {
    SearchQuery fresh(m_text, m_mode);
    fresh.m_expression = fresh.match(db);
    fresh.m_resolved = true;
    return fresh;
}

std::optional<QString> SearchQuery::match(const QSqlDatabase& db) const {
    if (m_resolved) return m_expression;
    // Consecutive numeric components joined by punctuation make one FTS
    // phrase. Words beside them still participate in ordinary expansion.
    static const QRegularExpression space(QStringLiteral(R"(\s+)"), QRegularExpression::UseUnicodePropertiesOption);
    static const QRegularExpression token(QStringLiteral(R"([\p{L}\p{N}\p{Co}][\p{L}\p{N}\p{M}\p{Co}]*)"));
    static const QRegularExpression latin(QStringLiteral(R"(^\p{Latin}{2,}$)"));
    static const QRegularExpression accents(QStringLiteral(R"(\p{M}+)"));
    static const QRegularExpression english(QStringLiteral("^[a-z]{5,48}$"));
    static const QRegularExpression number(QStringLiteral(R"(\p{N})"));
    QStringList tokens;
    for (const auto& part : m_text.split(space, Qt::SkipEmptyParts)) {
        auto words = token.globalMatch(part);
        bool previousNumeric = false;
        while (words.hasNext()) {
            const auto word = words.next().captured();
            const bool numeric = number.match(word).hasMatch();
            if (numeric && previousNumeric) tokens.last() += ' ' + word;
            else tokens << word;
            previousNumeric = numeric;
        }
    }
    QStringList groups;
    QHash<QString, QStringList> corrections;
    int remainingCorrections = 4;
    for (qsizetype i = 0; i < tokens.size(); ++i) {
        const auto& literal = tokens.at(i);
        const auto word = literal.toLower().normalized(QString::NormalizationForm_C);
        const bool expand = m_mode == SearchMode::Expanded;
        const bool prefix = expand && i + 1 == tokens.size() && !number.match(literal).hasMatch();
        QStringList alternatives{'"' + literal + (prefix ? "\"*" : "\"")};
        if (expand && latin.match(word).hasMatch()) {
            auto forms = inflections(word);
            // Match the accent-folded vocabulary for Latin spelling corrections.
            // Cap distinct probes as well as misses, including on large pastes.
            const auto folded = word.normalized(QString::NormalizationForm_D).remove(accents);
            if (english.match(folded).hasMatch()) {
                if (!corrections.contains(literal) && corrections.size() < 64 && remainingCorrections > 0) {
                    const auto hits = suggestions(db, literal, folded, remainingCorrections);
                    if (!hits) return std::nullopt;
                    corrections.insert(literal, *hits);
                }
                forms << corrections.value(literal);
            }
            forms.removeDuplicates();
            for (const auto& form : forms) alternatives << '"' + form + '"';
        }
        groups << '(' + alternatives.join(" OR ") + ')';
    }
    groups.removeDuplicates();
    return groups.join(" AND ");
}

}
