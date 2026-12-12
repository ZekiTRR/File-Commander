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
    const std::array<const char16_t*, 20> values{u"10", u"9", u"5", u"a", u"!", u"01", u"file",
                                                u"file1", u"file02", u"файл", u"файл10", u"файл2", u"Файл", u"ФАЙЛ10",
                                                u"", u" ", u"b2", u"b10", u"B2", u"0009"};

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
    const std::array<const char16_t*, 20> values{u"10", u"9", u"5", u"a", u"!", u"01", u"file",
                                                 u"file1", u"file02", u"файл", u"файл10", u"файл2", u"Файл", u"ФАЙЛ10",
                                                 u"", u" ", u"b2", u"b10", u"B2", u"0009"};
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