#include "SearchQuery.h"
#include <QRegularExpression>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <algorithm>

namespace rill {
namespace {

QStringList plurals(const QString& word) {
    if (word.endsWith('z') && !word.endsWith("zz")) return {word + "zes", word + "es"};
    if (word.endsWith('o')) return {word + 's', word + "es"};
    if (word.endsWith('y') && word.size() > 1 && !QStringLiteral("aeiou").contains(word.at(word.size() - 2)))
        return {word.chopped(1) + "ies"};
    if (word.endsWith('s') || word.endsWith('x') || word.endsWith('z') || word.endsWith("ch") || word.endsWith("sh"))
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
QStringList suggestions(const QSqlDatabase& db, const QString& word, int& remaining) {
    QSqlQuery q(db);
    if (!q.exec("CREATE VIRTUAL TABLE IF NOT EXISTS temp.search_terms USING fts5vocab(main, articles_fts, 'row')"))
        return {};
    q.prepare("SELECT 1 FROM temp.search_terms WHERE term = ?");
    q.addBindValue(word);
    if (!q.exec() || q.next()) return {};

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
        q.prepare(QStringLiteral("SELECT doc, term FROM temp.search_terms WHERE term IN (%1) "
                                 "ORDER BY doc DESC, term LIMIT 4").arg(QStringList(batch.size(), "?").join(',')));
        for (const auto& candidate : batch) q.addBindValue(candidate);
        if (!q.exec()) return {};
        while (q.next()) ranked.emplaceBack(-q.value(0).toLongLong(), q.value(1).toString());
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
    return fresh;
}

QString SearchQuery::match(const QSqlDatabase& db) const {
    if (!m_expression.isNull()) return m_expression;
    // Keep each whitespace-delimited number as a quoted phrase. SQLite's
    // tokenizer decides which punctuation separates its components.
    static const QRegularExpression space(QStringLiteral(R"(\s+)"), QRegularExpression::UseUnicodePropertiesOption);
    static const QRegularExpression token(QStringLiteral(R"([\p{L}\p{Co}][\p{L}\p{M}\p{Co}]*)"));
    static const QRegularExpression latin(QStringLiteral(R"(^\p{Latin}{2,}$)"));
    static const QRegularExpression english(QStringLiteral("^[a-z]{2,}$"));
    static const QRegularExpression number(QStringLiteral(R"(\p{N})"));
    QStringList tokens;
    for (auto part : m_text.split(space, Qt::SkipEmptyParts)) {
        if (number.match(part).hasMatch()) {
            tokens << part.remove('"');
        } else {
            auto words = token.globalMatch(part);
            while (words.hasNext()) tokens << words.next().captured();
        }
    }
    QStringList groups;
    int remainingCorrections = 4;
    for (qsizetype i = 0; i < tokens.size(); ++i) {
        const auto& literal = tokens.at(i);
        const auto word = literal.toLower().normalized(QString::NormalizationForm_C);
        const bool expand = m_mode == SearchMode::Expanded;
        const bool prefix = expand && i + 1 == tokens.size() && !number.match(literal).hasMatch();
        QStringList alternatives{'"' + literal + (prefix ? "\"*" : "\"")};
        if (expand && latin.match(word).hasMatch()) {
            auto forms = inflections(word);
            if (word.size() >= 5 && word.size() <= 48 && remainingCorrections > 0 && english.match(word).hasMatch())
                forms << suggestions(db, word, remainingCorrections);
            forms.removeDuplicates();
            for (const auto& form : forms) alternatives << '"' + form + '"';
        }
        groups << '(' + alternatives.join(" OR ") + ')';
    }
    return groups.join(" AND ");
}

}
