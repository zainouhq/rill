#include "SearchQuery.h"
#include "Log.h"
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
    // Avoid two-letter stems and ambiguous function words, while keeping
    // ordinary short nouns such as box, bus and day.
    if (word == "its" || word == "does" || word == "new" || word == "news") return {};
    auto forms = plurals(word);
    if (word.endsWith('s')) {
        for (const auto& stem : {word.chopped(1), word.chopped(2), word.chopped(3) + 'y', word.chopped(3)})
            if (stem.size() >= 3 && plurals(stem).contains(word)) forms << stem;
    }
    return forms;
}

// FTS5 + requires adjacency. Limit phrase variants for punctuation-heavy
// input. Always extend existing variants with the literal, even at the cap.
void appendWord(QStringList& variants, const QStringList& choices) {
    constexpr int maxVariants = 32;
    const auto count = variants.size();
    for (qsizetype i = 0; i < count; ++i) {
        if (!variants[i].isEmpty()) variants[i] += " + ";
        for (qsizetype j = 1; j < choices.size() && variants.size() < maxVariants; ++j)
            variants << variants.at(i) + choices.at(j);
        variants[i] += choices.first();
    }
}

// Probe only the one-edit neighbourhood, even in a very large library. The live
// FTS vocabulary sees inserts, replacements and deletes from any connection.
std::optional<QStringList> suggestions(const QSqlDatabase& db, const QString& where,
                                       const QVariantList& binds, const QString& probe,
                                       const QString& word, int& remaining) {
    QSqlQuery q(db);
    // Let unicode61 check the typed token (or final prefix) in this view.
    // Its default accent rules keep some multiply accented letters intact.
    if (!q.prepare("SELECT 1 FROM articles_fts f JOIN articles a ON a.id = f.rowid "
                   "WHERE articles_fts MATCH ? AND " + where + " LIMIT 1")) return std::nullopt;
    q.addBindValue(probe);
    for (const auto& value : binds) q.addBindValue(value);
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
        // Find existing spellings first, then walk each matching document once.
        // Repeated words in long bodies have no extra weight or per-instance join.
        const auto sql = QStringLiteral(
            "WITH terms AS MATERIALIZED (SELECT term FROM temp.search_terms WHERE term IN (%1)), "
            "ranked AS MATERIALIZED (SELECT term, (SELECT COUNT(*) FROM articles_fts f "
            "JOIN articles a ON a.id = f.rowid WHERE articles_fts MATCH terms.term AND %2) AS hits FROM terms) "
            "SELECT hits, term FROM ranked WHERE hits > 0 ORDER BY hits DESC, term LIMIT 4");
        const auto statement = sql.arg(QStringList(batch.size(), "?").join(','), where);
        if (!q.prepare(statement)) {
            // First missing word on this connection creates the transient vocabulary.
            if (!q.exec("CREATE VIRTUAL TABLE temp.search_terms USING fts5vocab(main, articles_fts, 'row')")
                || !q.prepare(statement)) return std::nullopt;
        }
        for (const auto& candidate : batch) q.addBindValue(candidate);
        for (const auto& value : binds) q.addBindValue(value);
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

std::optional<QString> SearchQuery::match(const QSqlDatabase& db, const QString& where,
                                          const QVariantList& binds) const {
    static const QRegularExpression space(QStringLiteral(R"(\s+)"), QRegularExpression::UseUnicodePropertiesOption);
    static const QRegularExpression token(QStringLiteral(R"([\p{L}\p{N}\p{Co}][\p{L}\p{N}\p{M}\p{Co}]*)"));
    static const QRegularExpression latin(QStringLiteral(R"(^\p{Latin}{3,}$)"));
    static const QRegularExpression accents(QStringLiteral(R"(\p{M}+)"));
    static const QRegularExpression english(QStringLiteral("^[a-z]{5,48}$"));
    static const QRegularExpression number(QStringLiteral(R"(\p{N})"));
    QList<QStringList> phrases;
    for (const auto& part : m_text.split(space, Qt::SkipEmptyParts)) {
        auto words = token.globalMatch(part);
        QStringList phrase;
        while (words.hasNext()) phrase << words.next().captured();
        if (!phrase.isEmpty()) phrases << phrase;
    }

    QStringList groups;
    QHash<QString, QStringList> corrections;
    int remainingCorrections = 4;
    const bool expand = m_mode == SearchMode::Expanded;
    for (qsizetype i = 0; i < phrases.size(); ++i) {
        const auto& phrase = phrases.at(i);
        QStringList variants{QString()};
        for (qsizetype j = 0; j < phrase.size(); ++j) {
            const auto& literal = phrase.at(j);
            const bool prefix = expand && i + 1 == phrases.size() && j + 1 == phrase.size()
                                && !number.match(literal).hasMatch();
            const auto probe = '"' + literal + (prefix ? "\"*" : "\"");
            QStringList alternatives{probe};
            const auto word = literal.toLower().normalized(QString::NormalizationForm_C);
            if (expand && latin.match(word).hasMatch()) {
                auto forms = inflections(word);
                const auto folded = word.normalized(QString::NormalizationForm_D).remove(accents);
                if (english.match(folded).hasMatch()) {
                    if (!corrections.contains(probe) && corrections.size() < 64 && remainingCorrections > 0) {
                        const auto hits = suggestions(db, where, binds, probe, folded, remainingCorrections);
                        if (!hits) {
                            qCWarning(rillStore) << "Search vocabulary lookup failed";
                            return std::nullopt;
                        }
                        corrections.insert(probe, *hits);
                    }
                    forms << corrections.value(probe);
                }
                forms.removeDuplicates();
                for (const auto& form : forms) alternatives << '"' + form + '"';
            }

            appendWord(variants, alternatives);
        }
        groups << '(' + variants.join(" OR ") + ')';
    }
    groups.removeDuplicates();
    return groups.join(" AND ");
}

QString searchSource(const QString& match) {
    // FTS5 rebuilds a prefix phrase's merged doclist on every lookup by rowid.
    // Keep the MATCH scan outermost so a selective filter or the published_at
    // index cannot turn that cost into one rebuild per candidate article.
    return match.contains(QLatin1String("\"*")) ? QStringLiteral("articles_fts f CROSS JOIN articles a ON a.id = f.rowid")
                                                 : QStringLiteral("articles_fts f JOIN articles a ON a.id = f.rowid");
}

}
