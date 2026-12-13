#include "fccore/NaturalCompare.h"

#include <QTest>

#include <array>
#include <string>
#include <vector>

namespace {

int compare(const char16_t* lhs, const char16_t* rhs)
{
    return fc::naturalCompare(QStringView(lhs), QStringView(rhs));
}

} // namespace

class NaturalCompareTest final : public QObject
{
    Q_OBJECT

private slots:
    void ordersNumbersNumerically();
    void ordersNonAsciiDecimalDigits();
    void foldsAsciiCase();
    void foldsUnicodeCase();
    void sortsPrefixesFirst();
    void tieBreaksEqualNumbersByLength();
    void keepsStrictWeakOrdering();
    void keyMatchesComparator();
};

void NaturalCompareTest::ordersNumbersNumerically()
{
    QVERIFY(compare(u"file2", u"file10") < 0);
    QVERIFY(compare(u"file10", u"file2") > 0);
    QVERIFY(compare(u"chapter 9", u"chapter 10") < 0);
    QVERIFY(compare(u"a1b", u"a1a") > 0);
}

void NaturalCompareTest::ordersNonAsciiDecimalDigits()
{
    // Arabic-Indic (U+0662 = 2) and Extended Arabic-Indic (U+06F2 = 2)
    // digit runs order by numeric value, like ASCII runs.
    QVERIFY(compare(u"file\u0662", u"file10") < 0);
    QVERIFY(compare(u"file10", u"file\u0662") > 0);
    QVERIFY(compare(u"file\u06F2", u"file10") < 0);
    QVERIFY(compare(u"a\u0661\u0660b", u"a9b") > 0); // arabic "10" > "9"

    // Fullwidth digits (U+FF10..U+FF19) are decimal digits too.
    QVERIFY(compare(u"file\uFF12", u"file10") < 0);
    QVERIFY(compare(u"file\uFF12", u"file9") < 0);
    QVERIFY(compare(u"file\uFF11\uFF10", u"file9") > 0); // fullwidth "10" > "9"

    // One run may mix scripts: "1" + arabic 2 is the number 12.
    QVERIFY(compare(u"x1\u0662", u"x13") < 0);
    QVERIFY(compare(u"x1\u0662", u"x2") > 0);
    QVERIFY(compare(u"x\uFF11\u0662", u"x11") > 0);

    // Equal numeric value across scripts, equal digit count: equal.
    QCOMPARE(compare(u"1\u0662", u"\uFF11" u"2"), 0);
    QCOMPARE(compare(u"\u0661\u0662", u"12"), 0);

    // Equal value, different digit count: shorter run first, as for ASCII.
    QVERIFY(compare(u"\u0661", u"01") < 0);
    QVERIFY(compare(u"01", u"\u0661") > 0);
    QVERIFY(compare(u"1", u"\uFF10\uFF11") < 0); // "1" < fullwidth "01"

    // A number token still ranks like the digit '0' against other chars.
    QVERIFY(compare(u"\u0662", u"a") < 0);
    QVERIFY(compare(u"!", u"\uFF12") < 0);

    // Superscript two (U+00B2) is category No, not Nd: it stays an ordinary
    // character and ranks above a number token instead of comparing as 2.
    QVERIFY(compare(u"a2", u"a\u00B2") < 0);
    QVERIFY(compare(u"a\u00B2", u"a2") > 0);

    // Non-ASCII digits embedded after letters behave the same.
    QVERIFY(compare(u"файл\u0662", u"файл10") < 0);
}

void NaturalCompareTest::foldsAsciiCase()
{
    QCOMPARE(compare(u"ABC.txt", u"abc.TXT"), 0);
}

void NaturalCompareTest::foldsUnicodeCase()
{
    // Cyrillic, Greek and Latin-1 capitals fold like ASCII did.
    QCOMPARE(compare(u"Файл", u"файл"), 0);
    QCOMPARE(compare(u"ΑΛΦΑ", u"αλφα"), 0);
    QCOMPARE(compare(u"Äpfel", u"äpfel"), 0);
    QCOMPARE(compare(u"ΣΣ", u"σσ"), 0);
    // Folding does not disturb numeric runs on either side.
    QVERIFY(compare(u"ФАЙЛ10", u"файл2") > 0);
    QVERIFY(compare(u"файл2", u"ФАЙЛ10") < 0);
}

void NaturalCompareTest::sortsPrefixesFirst()
{
    QVERIFY(compare(u"a", u"a1") < 0);
    QVERIFY(compare(u"a1", u"a1b") < 0);
}

void NaturalCompareTest::tieBreaksEqualNumbersByLength()
{
    QVERIFY(compare(u"1", u"01") < 0);
}

void NaturalCompareTest::keepsStrictWeakOrdering()
{
    const std::array<const char16_t*, 25> values{u"10", u"9", u"5", u"a", u"!", u"01", u"file",
                                                u"file1", u"file02", u"файл", u"файл10", u"файл2", u"Файл", u"ФАЙЛ10",
                                                u"", u" ", u"b2", u"b10", u"B2", u"0009",
                                                u"file\u0662", u"file\uFF11\uFF10", u"a\u0661\u0662b", u"\u0661",
                                                u"x1\u0662"};

    for (const char16_t* lhs : values)
    {
        for (const char16_t* rhs : values)
        {
            const int forward = compare(lhs, rhs);
            const int backward = compare(rhs, lhs);
            QCOMPARE(forward > 0 ? -1 : (forward < 0 ? 1 : 0), backward);
        }
    }

    for (const char16_t* a : values)
    {
        for (const char16_t* b : values)
        {
            for (const char16_t* c : values)
            {
                if (compare(a, b) <= 0 && compare(b, c) <= 0)
                {
                    QVERIFY2(compare(a, c) <= 0, "transitivity violated");
                }
            }
        }
    }
}

void NaturalCompareTest::keyMatchesComparator()
{
    const std::array<const char16_t*, 25> values{u"10", u"9", u"5", u"a", u"!", u"01", u"file",
                                                 u"file1", u"file02", u"файл", u"файл10", u"файл2", u"Файл", u"ФАЙЛ10",
                                                 u"", u" ", u"b2", u"b10", u"B2", u"0009",
                                                 u"file\u0662", u"file\uFF11\uFF10", u"a\u0661\u0662b", u"\u0661",
                                                 u"x1\u0662"};
    std::vector<std::string> keys;
    keys.reserve(values.size());
    for (const char16_t* value : values)
    {
        std::string key;
        fc::appendNaturalKey(QStringView(value), key);
        keys.push_back(std::move(key));
    }

    const auto sign = [](int value) { return value > 0 ? 1 : (value < 0 ? -1 : 0); };
    for (std::size_t i = 0; i < values.size(); ++i)
    {
        for (std::size_t j = 0; j < values.size(); ++j)
        {
            QCOMPARE(sign(fc::compareNaturalKeys(keys[i], keys[j])),
                     sign(fc::naturalCompare(QStringView(values[i]), QStringView(values[j]))));
        }
    }
}

QTEST_APPLESS_MAIN(NaturalCompareTest)
#include "tst_naturalcompare.moc"