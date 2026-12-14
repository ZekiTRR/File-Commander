#include "fcui/TcColorScheme.h"

#include <QColor>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QRegularExpression>
#include <QResource>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>

namespace {

// COLORREF values are 0x00BBGGRR: 255 = red, 65280 = green, 16711680 = blue.
const QString g_fixture = QStringLiteral("[ColorTheme]\n"
                                         "Name=Fixture scheme\n"
                                         "\n"
                                         "[Colors]\n"
                                         "BackColor=255\n"
                                         "ForeColor=65280\n"
                                         "MarkColor=65535\n"
                                         "CursorColor=16711680\n"
                                         "CursorText=16777215\n"
                                         "BackColor2=128\n"
                                         "TreeLineColor=1193046\n"
                                         "ColorFilter1=*.txt *.log\n"
                                         "ColorFilter1Color=255\n"
                                         "ColorFilter2=*.bin\n"
                                         "ColorFilter2Color=16711680\n"
                                         "ColorFilter3=>Saved search\n"
                                         "ColorFilter3Color=65280\n"
                                         "ColorFilter4=*.tmp\n"
                                         "ColorFilter4Color=-1\n");

const QStringList g_paletteKeys = {
    QStringLiteral("window"),
    QStringLiteral("windowText"),
    QStringLiteral("base"),
    QStringLiteral("alternateBase"),
    QStringLiteral("text"),
    QStringLiteral("button"),
    QStringLiteral("buttonText"),
    QStringLiteral("brightText"),
    QStringLiteral("highlight"),
    QStringLiteral("highlightedText"),
    QStringLiteral("tooltipBase"),
    QStringLiteral("tooltipText"),
    QStringLiteral("link"),
    QStringLiteral("placeholderText"),
    QStringLiteral("disabledText"),
    QStringLiteral("disabledWindowText"),
    QStringLiteral("disabledButtonText"),
    QStringLiteral("disabledHighlight"),
    QStringLiteral("disabledHighlightedText"),
};

bool isHexColor(const QString& text)
{
    static const QRegularExpression pattern(QStringLiteral("^#[0-9a-fA-F]{6}$"));
    return pattern.match(text).hasMatch();
}

QString writeFixture(const QTemporaryDir& dir, const QString& fileName, const QString& text, bool utf16Le)
{
    const QString path = dir.filePath(fileName);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        return {};
    }
    if (utf16Le)
    {
        // Total Commander stores its schemes as UTF-16LE with a BOM.
        QByteArray data;
        data.reserve(2 + text.size() * 2);
        data.append('\xFF');
        data.append('\xFE');
        for (qsizetype i = 0; i < text.size(); ++i)
        {
            const char16_t unit = text.at(i).unicode();
            data.append(static_cast<char>(unit & 0xFF));
            data.append(static_cast<char>((unit >> 8) & 0xFF));
        }
        file.write(data);
    }
    else
    {
        file.write(text.toUtf8());
    }
    file.close();
    return path;
}

} // namespace

class TcColorSchemeTest final : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void convertsUtf16Scheme();
    void convertsUtf8Scheme();
    void fallsBackToDarkSection();
    void rejectsMissingFile();
    void builtinSchemesLoad();
};

void TcColorSchemeTest::initTestCase()
{
    // The built-in schemes are Qt resources of the fcui library; the qrc
    // object of a static library is only linked in when referenced.
    Q_INIT_RESOURCE(resources);
}

void TcColorSchemeTest::convertsUtf16Scheme()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // Total Commander writes its schemes as UTF-16 with a BOM.
    const QString path = writeFixture(dir, QStringLiteral("fixture.ini"), g_fixture, true);
    QVERIFY(!path.isEmpty());

    QString error = QStringLiteral("not cleared");
    const QJsonObject palette = fc::TcColorScheme::fromTcSchemeFile(path, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY(!palette.isEmpty());

    for (const QString& key : g_paletteKeys)
    {
        QVERIFY2(palette.contains(key), qPrintable(key));
        QVERIFY2(isHexColor(palette.value(key).toString()), qPrintable(key));
    }

    // COLORREF 0x00BBGGRR is converted to RGB.
    QCOMPARE(palette.value(QStringLiteral("base")).toString(), QStringLiteral("#ff0000"));
    QCOMPARE(palette.value(QStringLiteral("text")).toString(), QStringLiteral("#00ff00"));
    QCOMPARE(palette.value(QStringLiteral("highlight")).toString(), QStringLiteral("#0000ff"));
    QCOMPARE(palette.value(QStringLiteral("highlightedText")).toString(), QStringLiteral("#ffffff"));
    QCOMPARE(palette.value(QStringLiteral("alternateBase")).toString(), QStringLiteral("#800000"));
    QCOMPARE(palette.value(QStringLiteral("markColor")).toString(), QStringLiteral("#ffff00"));
    QCOMPARE(palette.value(QStringLiteral("treeLineColor")).toString(), QStringLiteral("#563412"));
    QCOMPARE(palette.value(QStringLiteral("name")).toString(), QStringLiteral("Fixture scheme"));

    const QJsonArray filters = palette.value(QStringLiteral("colorFilters")).toArray();
    QCOMPARE(static_cast<int>(filters.size()), 3);
    QCOMPARE(filters.at(0).toObject().value(QStringLiteral("mask")).toString(), QStringLiteral("*.txt *.log"));
    QCOMPARE(filters.at(0).toObject().value(QStringLiteral("color")).toString(), QStringLiteral("#ff0000"));
    QCOMPARE(filters.at(1).toObject().value(QStringLiteral("color")).toString(), QStringLiteral("#0000ff"));
    QCOMPARE(filters.at(2).toObject().value(QStringLiteral("mask")).toString(), QStringLiteral(">Saved search"));

    const QJsonArray fileColors = palette.value(QStringLiteral("fcFileColorsV1")).toArray();
    QCOMPARE(static_cast<int>(fileColors.size()), 3);
    QCOMPARE(fileColors.at(0).toObject().value(QStringLiteral("pattern")).toString(), QStringLiteral("*.txt"));
    QCOMPARE(fileColors.at(0).toObject().value(QStringLiteral("color")).toString(), QStringLiteral("#ff0000"));
    QCOMPARE(fileColors.at(1).toObject().value(QStringLiteral("pattern")).toString(), QStringLiteral("*.log"));
    QCOMPARE(fileColors.at(2).toObject().value(QStringLiteral("pattern")).toString(), QStringLiteral("*.bin"));
    QCOMPARE(fileColors.at(2).toObject().value(QStringLiteral("color")).toString(), QStringLiteral("#0000ff"));
}

void TcColorSchemeTest::convertsUtf8Scheme()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeFixture(dir, QStringLiteral("fixture.ini"), g_fixture, false);
    QVERIFY(!path.isEmpty());

    const QJsonObject palette = fc::TcColorScheme::fromTcSchemeFile(path);
    QCOMPARE(palette.value(QStringLiteral("base")).toString(), QStringLiteral("#ff0000"));
    QCOMPARE(palette.value(QStringLiteral("name")).toString(), QStringLiteral("Fixture scheme"));
}

void TcColorSchemeTest::fallsBackToDarkSection()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString text = QStringLiteral("[Colors]\n"
                                        "BackColor=0\n"
                                        "[ColorsDark]\n"
                                        "ForeColor=255\n");
    const QString path = writeFixture(dir, QStringLiteral("fallback.ini"), text, true);
    QVERIFY(!path.isEmpty());

    const QJsonObject palette = fc::TcColorScheme::fromTcSchemeFile(path);
    QCOMPARE(palette.value(QStringLiteral("base")).toString(), QStringLiteral("#000000"));
    QCOMPARE(palette.value(QStringLiteral("text")).toString(), QStringLiteral("#ff0000"));
}

void TcColorSchemeTest::rejectsMissingFile()
{
    QString error;
    const QJsonObject palette =
        fc::TcColorScheme::fromTcSchemeFile(QStringLiteral("this-file-does-not-exist.ini"), &error);
    QVERIFY(palette.isEmpty());
    QVERIFY(!error.isEmpty());
}

void TcColorSchemeTest::builtinSchemesLoad()
{
    const QStringList names = fc::TcColorScheme::builtinSchemeNames();
    const QDir resources(QStringLiteral(":/tc_themes"));
    const auto files = resources.entryList({QStringLiteral("*.json")}, QDir::Files);
    QVERIFY(names.size() >= 31);
    QCOMPARE(names.size(), files.size());
    QSet<QString> seen;
    for (const QString& name : names)
    {
        const QString normalized = name.trimmed().toCaseFolded();
        QVERIFY(!normalized.isEmpty());
        QVERIFY2(!seen.contains(normalized), qPrintable(name));
        seen.insert(normalized);
        const QJsonObject scheme = fc::TcColorScheme::builtinScheme(name);
        QCOMPARE(scheme.value(QStringLiteral("name")).toString().trimmed(), name);
        for (const QString& key : g_paletteKeys)
        {
            const QString color = scheme.value(key).toString();
            QVERIFY2(isHexColor(color) && QColor(color).isValid(), qPrintable(name + QStringLiteral(": ") + key));
        }
    }
}

QTEST_GUILESS_MAIN(TcColorSchemeTest)
#include "tst_tccolorscheme.moc"
