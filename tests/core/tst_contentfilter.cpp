#include <QtTest>
#include <QElapsedTimer>
#include "parse/ContentFilter.h"

using namespace rill;

namespace {
FilterRule plain(const QString& pattern, bool title = true, bool summary = true) {
    FilterRule r; r.pattern = pattern; r.title = title; r.summary = summary;
    return r;
}
FilterRule regex(const QString& pattern) {
    FilterRule r = plain(pattern); r.regex = true;
    return r;
}
bool hides(const FilterRule& rule, const QString& title, const QString& summary = {}) {
    return ContentFilter({rule}).matchingRule({title, summary}).has_value();
}
}

class tst_contentfilter : public QObject {
    Q_OBJECT
private slots:
    void plainTermsMatchWholeWordsIgnoringCase() {
        const auto rule = plain("crypto");
        QVERIFY(hides(rule, "Crypto winter is over"));
        QVERIFY(hides(rule, "Why CRYPTO failed"));
        QVERIFY(hides(rule, "", "The crypto, explained."));
        QVERIFY(!hides(rule, "Cryptography for beginners"));
        QVERIFY(!hides(rule, "Encrypto"));
        QVERIFY(hides(plain("čaj"), "ČAJ o páté"));
        QVERIFY(!hides(plain("čaj"), "Čajovna"));
    }
    void plainPhrasesAndPunctuation() {
        QVERIFY(hides(plain("  apple   watch "), "New Apple\u00a0Watch leaks"));
        QVERIFY(!hides(plain("apple watch"), "Apple watches"));
        QVERIFY(hides(plain("C++"), "Modern C++ tips"));
        QVERIFY(hides(plain("C++"), "c++20"));       // a symbol edge needs no word boundary
        QVERIFY(hides(plain("(sponsored)"), "Great deal (Sponsored)"));
        QVERIFY(hides(plain(".*"), "Literal .* in a title"));   // plain terms are never regexes
        QVERIFY(!hides(plain(".*"), "Nothing to see"));
    }
    void fieldsAreIndependent() {
        QVERIFY(!hides(plain("deal", true, false), "Today", "Great deal"));
        QVERIFY(hides(plain("deal", false, true), "Today", "Great deal"));
        QVERIFY(!hides(plain("deal", false, true), "Great deal", "Today"));
    }
    void anyChosenFieldMatches() {
        const FilterInput article{"Title one", "Summary two", "Ada Three", "Body four", "https://x.example/tag/five"};
        for (const auto& [word, field] : {std::pair{"one", &FilterRule::title}, {"two", &FilterRule::summary},
                                          {"three", &FilterRule::author}, {"four", &FilterRule::text}, {"five", &FilterRule::link}}) {
            auto rule = plain(word, false, false);
            rule.*field = true;
            QVERIFY2(ContentFilter({rule}).matchingRule(article), word);
            // Every field but this one.
            auto others = plain(word);
            others.author = others.text = others.link = true;
            others.*field = false;
            QVERIFY2(!ContentFilter({others}).matchingRule(article), word);
            others.*field = true;
            QVERIFY2(ContentFilter({others}).matchingRule(article), word);
        }
        QVERIFY(!ContentFilter({plain("four")}).reads().text);
        auto text = plain("four"); text.text = true;
        QVERIFY(ContentFilter({text}).reads().text);
        text.enabled = false;
        QVERIFY(!ContentFilter({text}).reads().text);
    }
    void onlyTheStartOfALongTextCounts() {
        auto rule = plain("needle"); rule.text = true;
        const auto at = [&](int position) {
            FilterInput article;
            article.text = QString("a ").repeated(position / 2) + "needle";
            return ContentFilter({rule}).matchingRule(article).has_value();
        };
        QVERIFY(at(ContentFilter::kMaxTextLength - 6));
        QVERIFY(!at(ContentFilter::kMaxTextLength));
        // The cut must not leave half a character, which no pattern can match against.
        FilterInput article;
        article.text = "needle " + QString(ContentFilter::kMaxTextLength - 8, 'a') + QString::fromUtf8("\U0001F30D");
        QVERIFY(article.text.at(ContentFilter::kMaxTextLength - 1).isHighSurrogate());
        QVERIFY(ContentFilter({rule}).matchingRule(article));
    }
    void everyMatchingRuleIsListed() {
        auto first = plain("alpha"); first.id = 7;
        auto second = plain("beta"); second.id = 9;
        auto feed = plain("alpha"); feed.id = 11; feed.feedId = 3;
        ContentFilter filter({first, second, feed});
        QCOMPARE(filter.matchingRules({"beta and alpha"}), (QList<qint64>{7, 9}));   // a limited rule waits for its feeds
        filter.limitTo(11, {3, 4});
        FilterInput article{"alpha"};
        article.feedId = 4;
        QCOMPARE(filter.matchingRules(article), (QList<qint64>{7, 11}));
        article.feedId = 5;
        QCOMPARE(filter.matchingRules(article), QList<qint64>{7});
    }
    void actingRulesNeedAnActionAndAPlace() {
        auto rule = plain("news"); rule.kind = FilterRule::Kind::Act;
        QVERIFY(ContentFilter::validate(rule).contains("what the rule does"));
        rule.star = true;
        QVERIFY(ContentFilter::validate(rule).isEmpty());
        // Everything new in one feed or folder, but never everywhere.
        for (const bool isRegex : {false, true}) {
            auto all = plain(" "); all.regex = isRegex; all.kind = FilterRule::Kind::Act; all.markRead = true;
            QVERIFY(ContentFilter::validate(all).contains("Enter"));
            all.accountId = 1;
            QVERIFY(ContentFilter::validate(all).contains("Enter"));
            all.accountId = 0; all.feedId = 3;
            QVERIFY(ContentFilter::validate(all).isEmpty());
            ContentFilter filter({all});
            filter.limitTo(0, {3});
            FilterInput article; article.feedId = 3;
            QCOMPARE(filter.matchingRules(article).size(), 1);
            all.title = all.summary = false;
            QVERIFY(ContentFilter::validate(all).contains("at least one part"));
            all.title = true;
            all.kind = FilterRule::Kind::Hide;
            QVERIFY(ContentFilter::validate(all).contains("Enter"));
        }
    }
    void regularExpressionsIgnoreCaseByDefault() {
        QVERIFY(hides(regex("^\\[ad\\]"), "[AD] Buy now"));
        QVERIFY(!hides(regex("^\\[ad\\]"), "Read [ad] later"));
        QVERIFY(hides(regex("colou?r"), "Colour theory"));
        QVERIFY(!hides(regex("(?-i)Rust"), "rust belt"));
        QVERIFY(hides(regex("(?-i)Rust"), "Rust 2.0"));
        QVERIFY(hides(regex("(foo|bar)+ baz"), "foobar baz"));
        QVERIFY(hides(regex("\\d{4} review"), "2026 review"));
    }
    void disabledAndInvalidRulesNeverMatch() {
        auto off = plain("news"); off.enabled = false;
        QVERIFY(ContentFilter({off}).isEmpty());
        QVERIFY(!ContentFilter({off}).matchingRule({"news", "news"}));
        QVERIFY(ContentFilter({regex("(unclosed")}).isEmpty());
        auto first = plain("alpha"); first.id = 7;
        auto second = plain("beta"); second.id = 9;
        QCOMPARE(*ContentFilter({first, second}).matchingRule({"beta and alpha"}), 7);
        QCOMPARE(*ContentFilter({first, second}).matchingRule({"beta"}), 9);
    }
    void validationExplainsRejectedRules_data() {
        QTest::addColumn<QString>("pattern");
        QTest::addColumn<bool>("isRegex");
        QTest::addColumn<QString>("reason");
        QTest::newRow("empty") << "   " << false << "Enter";
        QTest::newRow("long") << QString(201, 'a') << false << "200";
        QTest::newRow("syntax") << "(unclosed" << true << "Invalid regular expression";
        QTest::newRow("empty match") << "x*" << true << "empty";
        QTest::newRow("anchor") << "^" << true << "empty";
        QTest::newRow("backreference") << "(a)\\1" << true << "Back-references";
        QTest::newRow("named backreference") << "(?<x>a)\\k<x>" << true << "Back-references";
        QTest::newRow("recursion") << "a(?R)?b" << true << "Recursion";
        QTest::newRow("subroutine") << "(a)(?1)" << true << "Recursion";
        QTest::newRow("verb") << "(*LIMIT_MATCH=99999999)a" << true << "verbs";
        QTest::newRow("callout") << "a(?C1)b" << true << "Callouts";
        QTest::newRow("nested plus") << "(a+)+$" << true << "Nested repetition";
        QTest::newRow("nested star") << "(\\w*\\s?)*x" << true << "Nested repetition";
        QTest::newRow("nested bound") << "(a+){10}b" << true << "Nested repetition";
        QTest::newRow("deep nesting") << "((ab+)c)+" << true << "Nested repetition";
        QTest::newRow("large bound") << "(?:x[a-z]{1,500})+" << true << "Nested repetition";
        QTest::newRow("overlapping alternation") << "(a|aa)+$" << true << "too slow";
        QTest::newRow("overlapping classes") << "^(\\w|\\w\\w)+$" << true << "too slow";
    }
    void validationExplainsRejectedRules() {
        QFETCH(QString, pattern);
        QFETCH(bool, isRegex);
        QFETCH(QString, reason);
        auto rule = plain(pattern);
        rule.regex = isRegex;
        QElapsedTimer timer; timer.start();
        const auto error = ContentFilter::validate(rule);
        QVERIFY2(error.contains(reason), qPrintable(error));
        QVERIFY2(timer.elapsed() < 2000, "validation must not freeze");
        // Building a filter skips only the timing probe; the match limit bounds those rules.
        QCOMPARE(ContentFilter({rule}).isEmpty(), !error.startsWith("This pattern is too slow"));
    }
    void storedRulesNeverDependOnTiming() {
        // A rule saved earlier must keep hiding articles even when this
        // machine would time its probes differently now.
        const auto rule = regex("(a|aa)+$");
        QVERIFY(ContentFilter::validate(rule).startsWith("This pattern is too slow"));
        const ContentFilter filter({rule});
        QVERIFY(!filter.isEmpty());
        QVERIFY(filter.matchingRule({"aaaa"}));
        QVERIFY(!filter.matchingRule({"aaab"}));
        for (int i = 0; i < 200; ++i)
            QVERIFY(!ContentFilter({regex("\\b(bitcoin|ethereum|nft)s?\\b")}).isEmpty());
    }
    void validationNeedsAField() {
        QVERIFY(ContentFilter::validate(plain("x", false, false)).contains("at least one part"));
    }
    void validationAcceptsOrdinaryPatterns_data() {
        QTest::addColumn<QString>("pattern");
        QTest::addColumn<bool>("isRegex");
        QTest::newRow("word") << "sponsored" << false;
        QTest::newRow("symbols") << "a+b (c)*" << false;
        QTest::newRow("max length") << QString(200, 'a') << false;
        QTest::newRow("alternation") << "\\b(bitcoin|ethereum|nft)s?\\b" << true;
        QTest::newRow("bounded group") << "(ab+)?c" << true;
        QTest::newRow("repeated literal group") << "(?:ha)+!" << true;
        QTest::newRow("class repetition") << "^\\[[^\\]]+\\]" << true;
        QTest::newRow("escaped parens") << "\\(a+\\)+" << true;
        QTest::newRow("quoted") << "\\Q(a+)+\\E" << true;
        QTest::newRow("class with paren") << "[(]a+[)]+" << true;
        QTest::newRow("flags") << "(?-i)Apple|(?i:samsung)" << true;
        QTest::newRow("lookahead") << "deal(?! of the day)" << true;
        QTest::newRow("required literal") << "(a|a)*b" << true;   // PCRE2 rejects text without a b at once
    }
    void validationAcceptsOrdinaryPatterns() {
        QFETCH(QString, pattern);
        QFETCH(bool, isRegex);
        auto rule = plain(pattern);
        rule.regex = isRegex;
        const auto error = ContentFilter::validate(rule);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QVERIFY(!ContentFilter({rule}).isEmpty());
    }
    void matchingIsBoundedForLongText() {
        // The stored summary is short, but a title can be long. Even a rule
        // that slipped past validation must not stall on one article.
        const auto slow = ContentFilter::compile(regex("(a|aa)+$"));
        QVERIFY(slow.isValid());
        const QString text = QString(4000, 'a') + '!';
        QElapsedTimer timer; timer.start();
        for (int i = 0; i < 5; ++i) (void)slow.match(text.left(ContentFilter::kMaxFieldLength));
        QVERIFY2(timer.elapsed() < 2000, qPrintable(QString::number(timer.elapsed())));
    }
    void statisticsTrackTimePerRule() {
        auto a = plain("alpha"); a.id = 1;
        auto b = plain("beta"); b.id = 2;
        ContentFilter filter({a, b});
        ContentFilter::Stats stats;
        QVERIFY(!filter.matchingRule({"gamma", "delta"}, &stats));
        QVERIFY(filter.matchingRule({"alpha"}, &stats));
        QCOMPARE(stats.value(1).evaluations, 2);
        QCOMPARE(stats.value(2).evaluations, 2);   // timed although the first rule already matched
    }
};

QTEST_GUILESS_MAIN(tst_contentfilter)
#include "tst_contentfilter.moc"
