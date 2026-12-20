#include "fpfs/ArchiveProvider.h"
#include "fpfs/PackerPluginBridge.h"

#include "fccore/PathUtils.h"
#include "fccore/Settings.h"

#include <QDateTime>
#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

namespace {

using namespace fc;

bool writeTextFile(const QString& path, const QByteArray& content)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(content) == content.size();
}

bool setModificationTime(const QString& path, const QDateTime& time)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadWrite))
    {
        return false;
    }
    return file.setFileTime(time, QFileDevice::FileModificationTime);
}

QByteArray readWholeFile(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        return {};
    }
    return file.readAll();
}

// Creates <tmp>/src/root.txt and <tmp>/src/sub/nested.txt; returns src dir.
QString makeSourceTree(const QString& root)
{
    const QString sourceDir = root + QStringLiteral("/src");
    QDir().mkpath(sourceDir + QStringLiteral("/sub"));
    writeTextFile(sourceDir + QStringLiteral("/root.txt"), QByteArrayLiteral("hello archive"));
    writeTextFile(sourceDir + QStringLiteral("/sub/nested.txt"), QByteArrayLiteral("nested payload 123"));
    return sourceDir;
}

const ArchiveEntry* findEntry(const ArchiveProvider& provider, const QString& leaf)
{
    for (const ArchiveEntry& entry : provider.entries())
    {
        if (entry.path.endsWith(leaf, Qt::CaseInsensitive) && !entry.isDirectory)
        {
            return &entry;
        }
    }
    return nullptr;
}

QString find7z()
{
    QString exe = QStandardPaths::findExecutable(QStringLiteral("7z"));
    if (!exe.isEmpty())
    {
        return exe;
    }
    const QStringList candidates = {
        QStringLiteral("C:/Program Files/7-Zip/7z.exe"),
        QStringLiteral("C:/Program Files (x86)/7-Zip/7z.exe"),
        QDir::homePath() + QStringLiteral("/scoop/shims/7z.exe"),
    };
    for (const QString& candidate : candidates)
    {
        if (QFileInfo::exists(candidate))
        {
            return candidate;
        }
    }
    return {};
}

QString fixturePath(const QString& relative)
{
#ifdef FC_TEST_FIXTURES_DIR
    const QString candidate = QStringLiteral(FC_TEST_FIXTURES_DIR) + u'/' + relative;
    if (QFileInfo::exists(candidate))
    {
        return candidate;
    }
#endif
    return QFINDTESTDATA(relative);
}

bool run7z(const QString& exe, const QStringList& arguments)
{
    QProcess process;
    process.start(exe, arguments);
    if (!process.waitForFinished(60000))
    {
        return false;
    }
    return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

} // namespace

class FpfsTest final : public QObject
{
    Q_OBJECT

private slots:
    void zipTarRoundTrips();
    void encryptedZipRoundTrip();
    void damagedZipDetected();
    void xzBzip2Streams();
    void encryptedSevenZip();
    void multiVolumeSevenZip();
    void extractWithReportPreservesTimesAndFiles();
    void extractConflictPolicies();
    void extractJournalCreatedEntries();
    void extractCancelRestoresReplacedEntry();
    void extractRefusesJunctionAncestor();
    void archiveEditRoundTrip();
    void streamedReadsMatchReadFile();
    void multiVolumeZipOpens();
    void multiMemberGzip();
    void misnamedArchiveOpensByContent();
    void openedArchiveDoesNotLockFile();
    void paxLongNameRoundTrip();
    void udfExtensionIsProbed();
    void repackArchiveEntryRoundtrip();
    void isoRockRidge();
    void spannedCabinet();
    void multiArcExternalRoundtrip();
    void multiArcExternalCreateRoundtrip();
    void createArchiveStagesTempAndKeepsTarget();
    void removeTreeQuietDoesNotFollowJunctions();
    void extractOverwriteHandlesLongBackupPath();
};

void FpfsTest::zipTarRoundTrips()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString sourceDir = makeSourceTree(temp.path());

    struct Case
    {
        CreateArchiveOptions::Format format;
        const char* suffix;
    };
    const Case cases[] = {
        {CreateArchiveOptions::Format::Zip, ".zip"},
        {CreateArchiveOptions::Format::Tar, ".tar"},
        {CreateArchiveOptions::Format::TarGz, ".tar.gz"},
        {CreateArchiveOptions::Format::SevenZip, ".7z"},
    };

    for (const Case& testCase : cases)
    {
        const QString archivePath = temp.path() + QStringLiteral("/out") + QLatin1String(testCase.suffix);
        CreateArchiveOptions options;
        options.format = testCase.format;
        options.compressionLevel = 6;
        const auto created = ArchiveProvider::createArchive(archivePath, {sourceDir}, options);
        QVERIFY2(created.has_value(),
                 qPrintable(QString::fromLatin1(testCase.suffix) + QStringLiteral(": create: ")
                            + (created ? QString{} : created.error())));

        auto opened = ArchiveProvider::open(archivePath);
        QVERIFY2(opened.has_value(),
                 qPrintable(QString::fromLatin1(testCase.suffix) + QStringLiteral(": open: ")
                            + (opened ? QString{} : opened.error())));
        const std::shared_ptr<ArchiveProvider> provider = *opened;

        const ArchiveEntry* root = findEntry(*provider, QStringLiteral("root.txt"));
        QVERIFY(root != nullptr);
        const auto rootData = provider->readFile(root->path);
        QVERIFY(rootData.has_value());
        QCOMPARE(*rootData, QByteArrayLiteral("hello archive"));

        const ArchiveEntry* nested = findEntry(*provider, QStringLiteral("nested.txt"));
        QVERIFY(nested != nullptr);
        const auto nestedData = provider->readFile(nested->path);
        QVERIFY(nestedData.has_value());
        QCOMPARE(*nestedData, QByteArrayLiteral("nested payload 123"));

        QVERIFY(provider->verify().has_value());
        const ArchiveInfo info = provider->info();
        QVERIFY(info.entryCount >= 2);
        QVERIFY(info.totalUncompressed >= 31);
    }
}

void FpfsTest::encryptedZipRoundTrip()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString sourceDir = makeSourceTree(temp.path());
    const QString archivePath = temp.path() + QStringLiteral("/secret.zip");

    CreateArchiveOptions options;
    options.compressionLevel = 6;
    options.password = QStringLiteral("correct horse battery");
    QVERIFY(ArchiveProvider::createArchive(archivePath, {sourceDir}, options).has_value());

    auto locked = ArchiveProvider::open(archivePath);
    QVERIFY(locked.has_value());
    QVERIFY((*locked)->info().anyEncrypted);
    const ArchiveEntry* entry = findEntry(**locked, QStringLiteral("root.txt"));
    QVERIFY(entry != nullptr);
    QVERIFY2(!(*locked)->readFile(entry->path).has_value(),
             "encrypted entry must not be readable without the password");

    auto unlocked = ArchiveProvider::open(archivePath, QStringLiteral("correct horse battery"));
    QVERIFY(unlocked.has_value());
    const ArchiveEntry* unlockedEntry = findEntry(**unlocked, QStringLiteral("root.txt"));
    QVERIFY(unlockedEntry != nullptr);
    const auto data = (*unlocked)->readFile(unlockedEntry->path);
    QVERIFY(data.has_value());
    QCOMPARE(*data, QByteArrayLiteral("hello archive"));
    QVERIFY((*unlocked)->verify().has_value());

    auto wrong = ArchiveProvider::open(archivePath, QStringLiteral("wrong password"));
    if (wrong.has_value())
    {
        const ArchiveEntry* wrongEntry = findEntry(**wrong, QStringLiteral("root.txt"));
        QVERIFY(wrongEntry != nullptr);
        QVERIFY(!(*wrong)->readFile(wrongEntry->path).has_value());
    }
}

void FpfsTest::damagedZipDetected()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString sourceDir = temp.path() + QStringLiteral("/src");
    QDir().mkpath(sourceDir);
    writeTextFile(sourceDir + QStringLiteral("/payload.txt"), QByteArrayLiteral("UNIQUEPAYLOAD0123456789"));

    const QString archivePath = temp.path() + QStringLiteral("/stored.zip");
    CreateArchiveOptions options;
    options.compressionLevel = 0; // stored: payload bytes appear verbatim
    QVERIFY(ArchiveProvider::createArchive(archivePath, {sourceDir}, options).has_value());

    QByteArray bytes = readWholeFile(archivePath);
    const qsizetype at = bytes.indexOf(QByteArrayLiteral("UNIQUEPAYLOAD"));
    QVERIFY(at >= 0);
    bytes[at + 3] = static_cast<char>(bytes[at + 3] ^ 0xFF);
    QVERIFY(writeTextFile(archivePath, bytes));

    auto opened = ArchiveProvider::open(archivePath);
    QVERIFY(opened.has_value());
    QVERIFY2(!(*opened)->verify().has_value(), "stored-byte damage must fail integrity verification");
}

void FpfsTest::xzBzip2Streams()
{
    const QString sevenZip = find7z();
    if (sevenZip.isEmpty())
    {
        QSKIP("7z.exe not available to build xz/bzip2 fixtures");
    }
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString textPath = temp.path() + QStringLiteral("/stream.txt");
    QVERIFY(writeTextFile(textPath, QByteArrayLiteral("single stream payload")));

    const struct
    {
        const char* createFlag;
        const char* suffix;
    } cases[] = {
        {"-txz", ".xz"},
        {"-tbzip2", ".bz2"},
    };
    for (const auto& testCase : cases)
    {
        const QString archivePath = temp.path() + QStringLiteral("/stream") + QLatin1String(testCase.suffix);
        QVERIFY2(run7z(sevenZip, {QStringLiteral("a"), QLatin1String(testCase.createFlag), archivePath, textPath}),
                 "7z fixture creation failed");
        auto opened = ArchiveProvider::open(archivePath);
        QVERIFY2(opened.has_value(),
                 qPrintable(archivePath + QStringLiteral(": ")
                            + (opened ? QString{} : opened.error())));
        QVERIFY(!(*opened)->entries().empty());
        const QString inner = (*opened)->entries().front().path;
        const auto data = (*opened)->readFile(inner);
        QVERIFY(data.has_value());
        QCOMPARE(*data, QByteArrayLiteral("single stream payload"));
        QVERIFY((*opened)->verify().has_value());
    }
}

void FpfsTest::encryptedSevenZip()
{
    const QString sevenZip = find7z();
    if (sevenZip.isEmpty())
    {
        QSKIP("7z.exe not available to build an encrypted 7z fixture");
    }
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString textPath = temp.path() + QStringLiteral("/hidden.txt");
    QVERIFY(writeTextFile(textPath, QByteArrayLiteral("classified")));

    const QString archivePath = temp.path() + QStringLiteral("/hidden.7z");
    // Note: header-encrypted 7z (-mhe=on) is not supported by libarchive;
    // file-content encryption with a plain header is.
    QVERIFY(run7z(sevenZip,
                  {QStringLiteral("a"), QStringLiteral("-psecret42"), archivePath, textPath}));

    auto locked = ArchiveProvider::open(archivePath);
    const bool readableWithoutPassword =
        locked.has_value() && !(*locked)->entries().empty()
        && (*locked)->readFile((*locked)->entries().front().path).has_value();
    QVERIFY2(!readableWithoutPassword, "encrypted 7z must not be readable without the password");

    // With 7z.exe available, encrypted content is read through the
    // external backend (libarchive cannot decrypt AES-encrypted folders).
    auto unlocked = ArchiveProvider::open(archivePath, QStringLiteral("secret42"));
    QVERIFY(unlocked.has_value());
    QVERIFY(!(*unlocked)->entries().empty());
    const auto data = (*unlocked)->readFile((*unlocked)->entries().front().path);
    QVERIFY2(data.has_value(),
             qPrintable(data ? QString{} : data.error()));
    QCOMPARE(*data, QByteArrayLiteral("classified"));

    // Creating an encrypted 7z through the provider (7z.exe, header
    // encrypted) round-trips the same way and stays unreadable without
    // the password.
    const QString createdPath = temp.path() + QStringLiteral("/created.7z");
    CreateArchiveOptions encOptions;
    encOptions.format = CreateArchiveOptions::Format::SevenZip;
    encOptions.password = QStringLiteral("secret42");
    const auto created = ArchiveProvider::createArchive(createdPath, {textPath}, encOptions);
    QVERIFY2(created.has_value(), qPrintable(created ? QString{} : created.error()));

    auto lockedCreated = ArchiveProvider::open(createdPath);
    const bool createdReadableWithoutPassword =
        lockedCreated.has_value() && !(*lockedCreated)->entries().empty()
        && (*lockedCreated)->readFile((*lockedCreated)->entries().front().path).has_value();
    QVERIFY2(!createdReadableWithoutPassword, "header-encrypted 7z must not be readable without the password");

    auto unlockedCreated = ArchiveProvider::open(createdPath, QStringLiteral("secret42"));
    QVERIFY(unlockedCreated.has_value());
    const ArchiveEntry* entry = findEntry(**unlockedCreated, QStringLiteral("hidden.txt"));
    QVERIFY(entry != nullptr);
    const auto createdData = (*unlockedCreated)->readFile(entry->path);
    QVERIFY(createdData.has_value());
    QCOMPARE(*createdData, QByteArrayLiteral("classified"));
}

void FpfsTest::multiVolumeSevenZip()
{
    if (find7z().isEmpty())
    {
        QSKIP("7z.exe not available to create/read multi-volume 7z archives");
    }
    QVERIFY(ArchiveProvider::isSupportedArchive(QStringLiteral("vol.7z.001")));

    QTemporaryDir temp;
    QVERIFY(temp.isValid());

    // ~200 KiB of deterministic pseudo-random bytes (LCG): no compression
    // benefit, so a 48 KiB volume size must produce several volumes.
    QByteArray payload;
    payload.resize(200 * 1024);
    quint32 state = 0x12345678u;
    for (qsizetype index = 0; index < payload.size(); ++index)
    {
        state = state * 1664525u + 1013904223u;
        payload[index] = static_cast<char>((state >> 24) & 0xFFu);
    }
    const QString sourcePath = temp.path() + QStringLiteral("/payload.bin");
    QVERIFY(writeTextFile(sourcePath, payload));

    const QString archivePath = temp.path() + QStringLiteral("/vol.7z");
    CreateArchiveOptions options;
    options.format = CreateArchiveOptions::Format::SevenZip;
    options.volumeSizeBytes = 48 * 1024;
    const auto created = ArchiveProvider::createArchive(archivePath, {sourcePath}, options);
    QVERIFY2(created.has_value(), qPrintable(created ? QString{} : created.error()));
    QVERIFY(QFileInfo::exists(temp.path() + QStringLiteral("/vol.7z.001")));
    QVERIFY(QFileInfo::exists(temp.path() + QStringLiteral("/vol.7z.002")));

    // Opening the first volume goes through 7z.exe (libarchive cannot read
    // volumes) and reads across the volume set.
    auto opened = ArchiveProvider::open(temp.path() + QStringLiteral("/vol.7z.001"));
    QVERIFY2(opened.has_value(), qPrintable(opened ? QString{} : opened.error()));
    const ArchiveEntry* entry = findEntry(**opened, QStringLiteral("payload.bin"));
    QVERIFY(entry != nullptr);
    const auto data = (*opened)->readFile(entry->path);
    QVERIFY2(data.has_value(), qPrintable(data ? QString{} : data.error()));
    QCOMPARE(*data, payload);
    QVERIFY((*opened)->verify().has_value());
}

void FpfsTest::multiMemberGzip()
{
    const QString sevenZip = find7z();
    if (sevenZip.isEmpty())
    {
        QSKIP("7z.exe not available to build gzip fixtures");
    }
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString onePath = temp.path() + QStringLiteral("/one.txt");
    const QString twoPath = temp.path() + QStringLiteral("/two.txt");
    QVERIFY(writeTextFile(onePath, QByteArrayLiteral("first member data")));
    QVERIFY(writeTextFile(twoPath, QByteArrayLiteral("second member data")));

    const QString oneGz = temp.path() + QStringLiteral("/one.gz");
    const QString twoGz = temp.path() + QStringLiteral("/two.gz");
    QVERIFY(run7z(sevenZip, {QStringLiteral("a"), QStringLiteral("-tgzip"), oneGz, onePath}));
    QVERIFY(run7z(sevenZip, {QStringLiteral("a"), QStringLiteral("-tgzip"), twoGz, twoPath}));

    const QString combinedPath = temp.path() + QStringLiteral("/combined.gz");
    QVERIFY(writeTextFile(combinedPath, readWholeFile(oneGz) + readWholeFile(twoGz)));

    auto opened = ArchiveProvider::open(combinedPath);
    QVERIFY(opened.has_value());
    // Concatenated gzip members decompress as one logical stream (the gzip
    // standard), so the two members surface as a single entry whose content
    // is the concatenation of both payloads.
    QCOMPARE(static_cast<int>((*opened)->entries().size()), 1);
    const auto combined = (*opened)->readFile((*opened)->entries().front().path);
    QVERIFY(combined.has_value());
    QCOMPARE(*combined, QByteArrayLiteral("first member datasecond member data"));
    QVERIFY((*opened)->verify().has_value());

    QByteArray damaged = readWholeFile(combinedPath);
    QVERIFY(damaged.size() > 16);
    damaged[damaged.size() - 8] = static_cast<char>(damaged[damaged.size() - 8] ^ 0xFF); // last member CRC
    const QString damagedPath = temp.path() + QStringLiteral("/damaged.gz");
    QVERIFY(writeTextFile(damagedPath, damaged));
    auto damagedOpened = ArchiveProvider::open(damagedPath);
    // The backend may reject the damaged stream at open time or only fail
    // the integrityread; either way the corruption must be reported.
    QVERIFY2(!damagedOpened.has_value() || !(*damagedOpened)->verify().has_value(),
             "corrupt member CRC must be detected");
}

void FpfsTest::misnamedArchiveOpensByContent()
{
    // Regression: a real 7z payload saved under a ".zip" name (the create
    // dialog's suggested path used to keep .zip when 7Z format was picked)
    // must still open, routed by content magic rather than suffix.
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString sourceDir = makeSourceTree(temp.path());
    const QString misnamedPath = temp.path() + QStringLiteral("/actually7z.zip");

    CreateArchiveOptions options;
    options.format = CreateArchiveOptions::Format::SevenZip;
    QVERIFY(ArchiveProvider::createArchive(misnamedPath, {sourceDir}, options).has_value());

    auto opened = ArchiveProvider::open(misnamedPath);
    QVERIFY2(opened.has_value(), qPrintable(opened ? QString{} : opened.error()));
    const ArchiveEntry* root = findEntry(**opened, QStringLiteral("root.txt"));
    QVERIFY(root != nullptr);
    const auto data = (*opened)->readFile(root->path);
    QVERIFY(data.has_value());
    QCOMPARE(*data, QByteArrayLiteral("hello archive"));
}

void FpfsTest::openedArchiveDoesNotLockFile()
{
    // Regression: backends used to hold the archive file open for the
    // provider's lifetime, so a browsed .zip/.tar could not be deleted
    // from the other panel (sharing violation).
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString sourceDir = makeSourceTree(temp.path());

    for (const char* suffix : {".zip", ".tar"})
    {
        const QString archivePath = temp.path() + QStringLiteral("/locked") + QLatin1String(suffix);
        CreateArchiveOptions options;
        options.format = QLatin1String(suffix) == QLatin1String(".tar") ? CreateArchiveOptions::Format::Tar
                                                                        : CreateArchiveOptions::Format::Zip;
        QVERIFY(ArchiveProvider::createArchive(archivePath, {sourceDir}, options).has_value());

        auto opened = ArchiveProvider::open(archivePath);
        QVERIFY(opened.has_value());
        std::shared_ptr<ArchiveProvider> provider = *opened;
        QVERIFY(!provider->entries().empty());
        QVERIFY2(QFile::remove(archivePath),
                 qPrintable(QStringLiteral("archive stays locked while provider is alive: %1").arg(archivePath)));
        if (QLatin1String(suffix) == QLatin1String(".zip")) {
            // The ZIP backend keeps a share-delete handle and the parsed
            // central directory, so reads still serve the listed snapshot
            // after the path is unlinked.
            const ArchiveEntry* root = findEntry(*provider, QStringLiteral("root.txt"));
            QVERIFY(root != nullptr);
            const auto rootData = provider->readFile(root->path);
            QVERIFY(rootData.has_value());
            QCOMPARE(*rootData, QByteArrayLiteral("hello archive"));
        }
    }
}

void FpfsTest::paxLongNameRoundTrip()
{
    // A 124-char file name cannot fit ustar (name field 100, prefix split
    // needs the leaf to fit 100), so the writer must emit a PAX extended
    // header and the reader must reconstruct the full path.
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString sourceDir = temp.path() + QStringLiteral("/src");
    QVERIFY(QDir().mkpath(sourceDir));
    const QString longLeaf = QString(120, u'a') + QStringLiteral(".txt");
    const QString longPath = sourceDir + u'/' + longLeaf;
    QVERIFY(writeTextFile(longPath, QByteArrayLiteral("long name payload")));
    const QString expectedEntry = QStringLiteral("src/") + longLeaf;

    for (const auto& testCase : {std::pair{CreateArchiveOptions::Format::Tar, QStringLiteral("long.tar")},
                                 std::pair{CreateArchiveOptions::Format::TarGz, QStringLiteral("long.tar.gz")}})
    {
        const QString archivePath = temp.path() + u'/' + testCase.second;
        CreateArchiveOptions options;
        options.format = testCase.first;
        options.compressionLevel = 6;
        QVERIFY2(ArchiveProvider::createArchive(archivePath, {sourceDir}, options).has_value(),
                 qPrintable(testCase.second + QStringLiteral(": create failed")));

        auto opened = ArchiveProvider::open(archivePath);
        QVERIFY2(opened.has_value(),
                 qPrintable(testCase.second + QStringLiteral(": ")
                            + (opened ? QString{} : opened.error())));
        const std::shared_ptr<ArchiveProvider> provider = *opened;
        const ArchiveEntry* entry = findEntry(*provider, longLeaf);
        QVERIFY2(entry != nullptr, qPrintable(testCase.second + QStringLiteral(": long-named entry missing")));
        QCOMPARE(entry->path, expectedEntry);
        const auto data = provider->readFile(entry->path);
        QVERIFY(data.has_value());
        QCOMPARE(*data, QByteArrayLiteral("long name payload"));
        QVERIFY(provider->verify().has_value());
    }
}

void FpfsTest::udfExtensionIsProbed()
{
    // No fixture generator is available in CI, so assert the routing only:
    // .udf must be a supported archive extension probed by libarchive,
    // not rejected up front as an unsupported format.
    QVERIFY(ArchiveProvider::isSupportedArchive(QStringLiteral("image.udf")));

    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString bogus = temp.path() + QStringLiteral("/bogus.udf");
    QVERIFY(writeTextFile(bogus, QByteArrayLiteral("this is not a UDF image")));
    const auto opened = ArchiveProvider::open(bogus);
    // Routing assertion: libarchive probes the file (it may even surface
    // the bytes as one raw entry); the failure mode being guarded against
    // is rejection up front as an unsupported extension.
    const QString errorText = opened.has_value() ? QStringLiteral("opened") : opened.error();
    QVERIFY2(opened.has_value() || !errorText.contains(QStringLiteral("Unsupported archive format")),
             qPrintable(errorText));
}

void FpfsTest::repackArchiveEntryRoundtrip()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString sourceDir = makeSourceTree(temp.path());
    const QString replacement = temp.path() + QStringLiteral("/replacement.txt");
    QVERIFY(writeTextFile(replacement, QByteArrayLiteral("REPLACED payload")));

    for (const auto& testCase : {std::pair{CreateArchiveOptions::Format::Zip, QStringLiteral("repack.zip")},
                                 std::pair{CreateArchiveOptions::Format::Tar, QStringLiteral("repack.tar")}})
    {
        const QString archivePath = temp.path() + u'/' + testCase.second;
        CreateArchiveOptions options;
        options.format = testCase.first;
        QVERIFY(ArchiveProvider::createArchive(archivePath, {sourceDir}, options).has_value());

        const auto repacked = ArchiveProvider::repackArchiveEntry(archivePath, QStringLiteral("src/root.txt"), replacement);
        QVERIFY2(repacked.has_value(),
                 qPrintable(testCase.second + QStringLiteral(": ")
                            + (repacked ? QString{} : repacked.error())));

        auto opened = ArchiveProvider::open(archivePath);
        QVERIFY(opened.has_value());
        const std::shared_ptr<ArchiveProvider> provider = *opened;
        const ArchiveEntry* root = findEntry(*provider, QStringLiteral("root.txt"));
        QVERIFY(root != nullptr);
        const auto rootData = provider->readFile(root->path);
        QVERIFY(rootData.has_value());
        QCOMPARE(*rootData, QByteArrayLiteral("REPLACED payload"));
        const ArchiveEntry* nested = findEntry(*provider, QStringLiteral("nested.txt"));
        QVERIFY(nested != nullptr);
        const auto nestedData = provider->readFile(nested->path);
        QVERIFY(nestedData.has_value());
        QCOMPARE(*nestedData, QByteArrayLiteral("nested payload 123"));
        QVERIFY(provider->verify().has_value());
    }
}

void FpfsTest::isoRockRidge()
{
    const QString isoPath = fixturePath(QStringLiteral("rockridge.iso"));
    if (isoPath.isEmpty())
    {
        QSKIP("rockridge.iso fixture not found");
    }
    auto opened = ArchiveProvider::open(isoPath);
    QVERIFY(opened.has_value());

    bool sawDirectory = false;
    bool sawShort = false;
    for (const ArchiveEntry& entry : (*opened)->list({}))
    {
        if (entry.path == QStringLiteral("Long Rock Ridge Directory") && entry.isDirectory)
        {
            sawDirectory = true;
        }
        if (entry.path.compare(QStringLiteral("SHORT.TXT"), Qt::CaseInsensitive) == 0)
        {
            sawShort = true;
        }
    }
    QVERIFY(sawDirectory);
    QVERIFY(sawShort);

    const auto data = (*opened)->readFile(QStringLiteral("Long Rock Ridge Directory/a Long Rock Ridge File Name.txt"));
    QVERIFY(data.has_value());
    QCOMPARE(*data, QByteArrayLiteral("hello iso"));
}

void FpfsTest::spannedCabinet()
{
    const QString cabPath = fixturePath(QStringLiteral("cabspan/span1.cab"));
    if (cabPath.isEmpty())
    {
        QSKIP("spanned cabinet fixture not found");
    }
    auto opened = ArchiveProvider::open(cabPath);
    QVERIFY(opened.has_value());
    const auto data = (*opened)->readFile(QStringLiteral("bigfile.bin"));
    QVERIFY2(data.has_value(), qPrintable(data ? QString{} : data.error()));
    QCOMPARE(data->size(), 6000);
    QVERIFY((*opened)->verify().has_value());
}

void FpfsTest::multiArcExternalRoundtrip()
{
    if (QStandardPaths::findExecutable(QStringLiteral("powershell")).isEmpty())
    {
        QSKIP("powershell not available to run the fake external archiver");
    }

    QTemporaryDir temp;
    QVERIFY(temp.isValid());

    // Fake MultiArc archiver: "list" prints the TSV listing protocol
    // (<innerPath>\t<size>\t<mtimeUnixSeconds>\t), "extract" writes the
    // entry's bytes to stdout. The archive path argument is ignored.
    const char* scriptText = R"PS($mode = $args[0]
if ($mode -eq "list") {
    Write-Output "# fake MultiArc listing"
    Write-Output "hello.txt`t13`t1700000000`t"
    Write-Output "sub/nested.txt`t8`t1700000000`t"
} elseif ($mode -eq "extract") {
    $inner = $args[2]
    $text = ""
    if ($inner -eq "hello.txt") { $text = "hello archive" }
    elseif ($inner -eq "sub/nested.txt") { $text = "nested!!" }
    else { exit 3 }
    $bytes = [System.Text.Encoding]::UTF8.GetBytes($text)
    $stdout = [System.Console]::OpenStandardOutput()
    $stdout.Write($bytes, 0, $bytes.Length)
    $stdout.Flush()
    exit 0
}
)PS";
    const QString scriptPath = temp.path() + QStringLiteral("/FakeArchiver.ps1");
    QVERIFY(writeTextFile(scriptPath, QByteArray(scriptText)));

    const QString archivePath = temp.path() + QStringLiteral("/dummy.xyzq");
    QVERIFY(writeTextFile(archivePath, QByteArrayLiteral("fake archive; the script ignores this content")));

    Settings& settings = Settings::instance();
    settings.initialize();
    const QString settingsKey = QStringLiteral("archives/externalArchiversV1");
    const QVariant previousValue = settings.value(settingsKey);
    // Restores the previous setting on every exit path (including QVERIFY
    // early returns): removes the key when it was absent before the test.
    struct SettingsRestoreGuard
    {
        Settings& settings;
        QString key;
        QVariant previous;
        bool hadPrevious;

        ~SettingsRestoreGuard()
        {
            if (hadPrevious)
            {
                settings.setValue(key, previous);
            }
            else
            {
                settings.remove(key);
            }
            settings.sync();
        }
    };
    const SettingsRestoreGuard restoreGuard{settings, settingsKey, previousValue, previousValue.isValid()};
    Q_UNUSED(restoreGuard);

    const QString commandPrefix =
        QStringLiteral("powershell -NoProfile -ExecutionPolicy Bypass -File \"%1\"").arg(scriptPath);
    QJsonObject definition;
    definition.insert(QStringLiteral("extensions"), QJsonArray{QStringLiteral("xyzq")});
    definition.insert(QStringLiteral("list"), commandPrefix + QStringLiteral(" list %A"));
    definition.insert(QStringLiteral("extract"), commandPrefix + QStringLiteral(" extract %A %F"));
    const QString definitionJson =
        QString::fromUtf8(QJsonDocument(QJsonArray{definition}).toJson(QJsonDocument::Compact));
    settings.setValue(settingsKey, definitionJson);
    settings.sync();

    QVERIFY2(ArchiveProvider::isSupportedArchive(archivePath),
             "external archiver definition must make .xyzq a supported archive");

    auto opened = ArchiveProvider::open(archivePath);
    QVERIFY2(opened.has_value(), qPrintable(opened ? QString{} : opened.error()));
    const std::shared_ptr<ArchiveProvider> provider = *opened;
    QCOMPARE(static_cast<int>(provider->entries().size()), 2);

    const ArchiveEntry* hello = findEntry(*provider, QStringLiteral("hello.txt"));
    QVERIFY(hello != nullptr);
    QCOMPARE(static_cast<qulonglong>(hello->size), 13ULL);
    QVERIFY(hello->modifiedTicks > 0);
    const auto helloData = provider->readFile(hello->path);
    QVERIFY2(helloData.has_value(), qPrintable(helloData ? QString{} : helloData.error()));
    QCOMPARE(*helloData, QByteArrayLiteral("hello archive"));

    const ArchiveEntry* nested = findEntry(*provider, QStringLiteral("nested.txt"));
    QVERIFY(nested != nullptr);
    QCOMPARE(nested->path, QStringLiteral("sub/nested.txt"));
    QCOMPARE(static_cast<qulonglong>(nested->size), 8ULL);
    const auto nestedData = provider->readFile(nested->path);
    QVERIFY2(nestedData.has_value(), qPrintable(nestedData ? QString{} : nestedData.error()));
    QCOMPARE(*nestedData, QByteArrayLiteral("nested!!"));

    QVERIFY(provider->verify().has_value());
}

void FpfsTest::multiArcExternalCreateRoundtrip()
{
    if (QStandardPaths::findExecutable(QStringLiteral("powershell")).isEmpty())
    {
        QSKIP("powershell not available to run the fake external archiver");
    }

    QTemporaryDir temp;
    QVERIFY(temp.isValid());

    // Fake MultiArc archiver storing payloads in a "<archive>.store" directory
    // (the archive path with its extension replaced by "store") next to a
    // placeholder archive file. CLI: <mode> <archive> [source|inner]. "add"
    // copies the source into the store preserving its basename (recursively
    // for directories), "list" prints the TSV listing protocol
    // (<innerPath>\t<size>\t<mtimeUnixSeconds>\t) for the stored files, and
    // "extract" writes the stored entry's bytes to stdout.
    const char* scriptText = R"PS($mode = $args[0]
$archive = $args[1]
$store = [System.IO.Path]::ChangeExtension($archive, "store")
if ($mode -eq "add") {
    $source = $args[2]
    New-Item -ItemType Directory -Path $store -Force | Out-Null
    if (-not (Test-Path -LiteralPath $archive)) {
        New-Item -ItemType File -Path $archive -Force | Out-Null
    }
    if (Test-Path -LiteralPath $source -PathType Container) {
        $destRoot = Join-Path $store (Split-Path -Leaf $source)
        New-Item -ItemType Directory -Path $destRoot -Force | Out-Null
        $sourcePrefix = $source.TrimEnd('\','/')
        Get-ChildItem -LiteralPath $source -Recurse -File -Force | ForEach-Object {
            $rel = $_.FullName.Substring($sourcePrefix.Length) -replace '^[\\/]+', ''
            $dest = Join-Path $destRoot $rel
            $destDir = Split-Path -Parent $dest
            if ($destDir -and -not (Test-Path -LiteralPath $destDir)) {
                New-Item -ItemType Directory -Path $destDir -Force | Out-Null
            }
            Copy-Item -LiteralPath $_.FullName -Destination $dest -Force
        }
    } else {
        Copy-Item -LiteralPath $source -Destination (Join-Path $store (Split-Path -Leaf $source)) -Force
    }
    exit 0
} elseif ($mode -eq "list") {
    if (Test-Path -LiteralPath $store -PathType Container) {
        $epoch = [datetime]::new(1970,1,1,0,0,0,[System.DateTimeKind]::Utc)
        Get-ChildItem -LiteralPath $store -Recurse -File -Force | ForEach-Object {
            $rel = ($_.FullName.Substring($store.Length) -replace '^[\\/]+', '') -replace '\\', '/'
            $unix = [long](($_.LastWriteTimeUtc - $epoch).TotalSeconds)
            [Console]::Out.WriteLine("$rel`t$($_.Length)`t$unix`t")
        }
    }
    exit 0
} elseif ($mode -eq "extract") {
    $inner = $args[2]
    $path = Join-Path $store ($inner -replace '/', '\')
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { [Console]::Error.WriteLine("not found: $inner"); exit 3 }
    $bytes = [System.IO.File]::ReadAllBytes($path)
    $stdout = [System.Console]::OpenStandardOutput()
    $stdout.Write($bytes, 0, $bytes.Length)
    $stdout.Flush()
    exit 0
} else {
    [Console]::Error.WriteLine("unknown mode: $mode")
    exit 2
}
)PS";
    const QString scriptPath = temp.path() + QStringLiteral("/FakeArchiver.ps1");
    QVERIFY(writeTextFile(scriptPath, QByteArray(scriptText)));

    const QString sourcePath = temp.path() + QStringLiteral("/hello.txt");
    QVERIFY(writeTextFile(sourcePath, QByteArrayLiteral("hello archive")));
    const QString sourceDir = temp.path() + QStringLiteral("/srcDir");
    QVERIFY(QDir().mkpath(sourceDir + QStringLiteral("/sub")));
    QVERIFY(writeTextFile(sourceDir + QStringLiteral("/inner.txt"), QByteArrayLiteral("inner payload")));
    QVERIFY(writeTextFile(sourceDir + QStringLiteral("/sub/nested.txt"), QByteArrayLiteral("nested payload")));

    // The archive paths must not exist yet: createArchive refuses existing files.
    const QString archivePath = temp.path() + QStringLiteral("/created.xyzq");
    const QString dirArchivePath = temp.path() + QStringLiteral("/dircreated.xyzq");
    const QString readOnlyArchivePath = temp.path() + QStringLiteral("/readonly.xyzr");

    Settings& settings = Settings::instance();
    settings.initialize();
    const QString settingsKey = QStringLiteral("archives/externalArchiversV1");
    const QVariant previousValue = settings.value(settingsKey);
    // Restores the previous setting on every exit path (including QVERIFY
    // early returns): removes the key when it was absent before the test.
    struct SettingsRestoreGuard
    {
        Settings& settings;
        QString key;
        QVariant previous;
        bool hadPrevious;

        ~SettingsRestoreGuard()
        {
            if (hadPrevious)
            {
                settings.setValue(key, previous);
            }
            else
            {
                settings.remove(key);
            }
            settings.sync();
        }
    };
    const SettingsRestoreGuard restoreGuard{settings, settingsKey, previousValue, previousValue.isValid()};
    Q_UNUSED(restoreGuard);

    const QString commandPrefix =
        QStringLiteral("powershell -NoProfile -ExecutionPolicy Bypass -File \"%1\"").arg(scriptPath);
    QJsonObject definition;
    definition.insert(QStringLiteral("extensions"), QJsonArray{QStringLiteral("xyzq")});
    definition.insert(QStringLiteral("list"), commandPrefix + QStringLiteral(" list %A"));
    definition.insert(QStringLiteral("extract"), commandPrefix + QStringLiteral(" extract %A %F"));
    definition.insert(QStringLiteral("add"), commandPrefix + QStringLiteral(" add %A %S"));
    // Separate definition without an "add" command: creation must be refused
    // as read-only even though browsing works.
    QJsonObject readOnlyDefinition;
    readOnlyDefinition.insert(QStringLiteral("extensions"), QJsonArray{QStringLiteral("xyzr")});
    readOnlyDefinition.insert(QStringLiteral("list"), commandPrefix + QStringLiteral(" list %A"));
    readOnlyDefinition.insert(QStringLiteral("extract"), commandPrefix + QStringLiteral(" extract %A %F"));
    const QString definitionJson =
        QString::fromUtf8(QJsonDocument(QJsonArray{definition, readOnlyDefinition}).toJson(QJsonDocument::Compact));
    settings.setValue(settingsKey, definitionJson);
    settings.sync();

    QVERIFY2(ArchiveProvider::isSupportedArchive(archivePath),
             "external archiver definition must make .xyzq a supported archive");

    // Format::Zip on purpose: routing must pick the external archiver by the
    // non-built-in suffix, not by the requested format.
    CreateArchiveOptions options;
    options.format = CreateArchiveOptions::Format::Zip;
    const auto created = ArchiveProvider::createArchive(archivePath, {sourcePath}, options);
    QVERIFY2(created.has_value(), qPrintable(created ? QString{} : created.error()));
    QVERIFY(QFileInfo::exists(archivePath));

    auto opened = ArchiveProvider::open(archivePath);
    QVERIFY2(opened.has_value(), qPrintable(opened ? QString{} : opened.error()));
    const std::shared_ptr<ArchiveProvider> provider = *opened;

    const ArchiveEntry* hello = findEntry(*provider, QStringLiteral("hello.txt"));
    QVERIFY(hello != nullptr);
    QCOMPARE(static_cast<qulonglong>(hello->size), 13ULL);
    const auto helloData = provider->readFile(hello->path);
    QVERIFY2(helloData.has_value(), qPrintable(helloData ? QString{} : helloData.error()));
    QCOMPARE(*helloData, QByteArrayLiteral("hello archive"));
    QVERIFY(provider->verify().has_value());

    // A directory source is passed to the archiver as-is (once per source);
    // the fake stores it recursively below its basename.
    const auto dirCreated = ArchiveProvider::createArchive(dirArchivePath, {sourceDir}, options);
    QVERIFY2(dirCreated.has_value(), qPrintable(dirCreated ? QString{} : dirCreated.error()));
    auto dirOpened = ArchiveProvider::open(dirArchivePath);
    QVERIFY2(dirOpened.has_value(), qPrintable(dirOpened ? QString{} : dirOpened.error()));
    const ArchiveEntry* nested = findEntry(**dirOpened, QStringLiteral("nested.txt"));
    QVERIFY(nested != nullptr);
    QCOMPARE(nested->path, QStringLiteral("srcDir/sub/nested.txt"));
    const auto nestedData = (*dirOpened)->readFile(nested->path);
    QVERIFY2(nestedData.has_value(), qPrintable(nestedData ? QString{} : nestedData.error()));
    QCOMPARE(*nestedData, QByteArrayLiteral("nested payload"));

    const auto blocked = ArchiveProvider::createArchive(readOnlyArchivePath, {sourcePath}, options);
    QVERIFY(!blocked.has_value());
    QVERIFY2(blocked.error().contains(QStringLiteral("read-only")), qPrintable(blocked.error()));
    QVERIFY(!QFileInfo::exists(readOnlyArchivePath));
}

void FpfsTest::extractWithReportPreservesTimesAndFiles()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString sourceDir = makeSourceTree(temp.path());

    // Even second: ZIP DOS time has 2-second granularity, TAR 1 second.
    const QDateTime rootTime = QDateTime::fromString(QStringLiteral("2020-01-02T03:04:06.000Z"), Qt::ISODateWithMs);
    const QDateTime nestedTime =
        QDateTime::fromString(QStringLiteral("2021-06-07T08:09:10.000Z"), Qt::ISODateWithMs);
    QVERIFY(rootTime.isValid() && nestedTime.isValid());
    QVERIFY(setModificationTime(sourceDir + QStringLiteral("/root.txt"), rootTime));
    QVERIFY(setModificationTime(sourceDir + QStringLiteral("/sub/nested.txt"), nestedTime));

    for (const auto& testCase : {std::pair{CreateArchiveOptions::Format::Zip, QStringLiteral("times.zip")},
                                 std::pair{CreateArchiveOptions::Format::Tar, QStringLiteral("times.tar")}})
    {
        const QString archivePath = temp.path() + u'/' + testCase.second;
        CreateArchiveOptions options;
        options.format = testCase.first;
        QVERIFY2(ArchiveProvider::createArchive(archivePath, {sourceDir}, options).has_value(),
                 qPrintable(testCase.second + QStringLiteral(": create failed")));

        auto opened = ArchiveProvider::open(archivePath);
        QVERIFY2(opened.has_value(),
                 qPrintable(testCase.second + QStringLiteral(": ")
                            + (opened ? QString{} : opened.error())));
        const std::shared_ptr<ArchiveProvider> provider = *opened;
        const ArchiveEntry* rootEntry = findEntry(*provider, QStringLiteral("root.txt"));
        QVERIFY(rootEntry != nullptr);
        QVERIFY2(rootEntry->modifiedTicks > 0,
                 qPrintable(testCase.second + QStringLiteral(": entry carries no timestamp to preserve")));

        const QString extractDir = temp.path() + QStringLiteral("/extract-") + testCase.second;
        const auto report = provider->extractWithReport(QString{}, extractDir);
        QVERIFY2(report.has_value(),
                 qPrintable(testCase.second + QStringLiteral(": extract: ")
                            + (report ? QString{} : report.error())));
        QCOMPARE(report->filesExtracted, std::uint64_t{2});
        QCOMPARE(report->bytesWritten, std::uint64_t{31}); // 13 + 18 payload bytes
        for (const ArchiveWarning& warning : report->warnings)
        {
            QVERIFY2(!warning.reason.contains(QStringLiteral("modification time"), Qt::CaseInsensitive),
                     qPrintable(testCase.second + QStringLiteral(": ") + warning.path + u": " + warning.reason));
        }

        const QString extractedRoot = extractDir + QStringLiteral("/src/root.txt");
        const QString extractedNested = extractDir + QStringLiteral("/src/sub/nested.txt");
        QCOMPARE(readWholeFile(extractedRoot), QByteArrayLiteral("hello archive"));
        QCOMPARE(readWholeFile(extractedNested), QByteArrayLiteral("nested payload 123"));

        const auto restoredRoot = QFileInfo(extractedRoot).lastModified().toSecsSinceEpoch();
        const auto restoredNested = QFileInfo(extractedNested).lastModified().toSecsSinceEpoch();
        QVERIFY2(qAbs(restoredRoot - rootTime.toSecsSinceEpoch()) <= 2,
                 qPrintable(testCase.second + QStringLiteral(": root mtime not preserved")));
        QVERIFY2(qAbs(restoredNested - nestedTime.toSecsSinceEpoch()) <= 2,
                 qPrintable(testCase.second + QStringLiteral(": nested mtime not preserved")));

        // Extraction may restore a read-only bit; make cleanup reliable.
        for (const QString& extracted : {extractedRoot, extractedNested})
        {
            QFile file(extracted);
            file.setPermissions(file.permissions() | QFileDevice::WriteOwner);
        }
    }
}

void FpfsTest::extractConflictPolicies()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString sourceDir = temp.path() + QStringLiteral("/conflict-src");
    QVERIFY(QDir().mkpath(sourceDir));
    QVERIFY(writeTextFile(sourceDir + QStringLiteral("/file.txt"), QByteArrayLiteral("archive")));
    const QString archivePath = temp.path() + QStringLiteral("/conflict.zip");
    CreateArchiveOptions createOptions;
    createOptions.format = CreateArchiveOptions::Format::Zip;
    const auto created =
        ArchiveProvider::createArchive(archivePath, {sourceDir + QStringLiteral("/file.txt")}, createOptions);
    QVERIFY2(created.has_value(), qPrintable(created ? QString{} : created.error()));
    auto opened = ArchiveProvider::open(archivePath);
    QVERIFY2(opened.has_value(), qPrintable(opened ? QString{} : opened.error()));
    const std::shared_ptr<ArchiveProvider> provider = *opened;

    QList<ExtractJournalEntry> journal;
    const auto optionsFor = [&journal](ExtractConflictPolicy policy) {
        ExtractOptions options;
        options.conflictPolicy = policy;
        options.journal = [&journal](const ExtractJournalEntry& entry) { journal.append(entry); };
        return options;
    };
    const auto prepareTarget = [&temp](const QString& name) {
        const QString target = temp.path() + u'/' + name;
        QDir().mkpath(target);
        writeTextFile(target + QStringLiteral("/file.txt"), QByteArrayLiteral("disk"));
        return target;
    };

    // Overwrite: the pre-existing file is moved aside and journaled Replaced.
    {
        const QString target = prepareTarget(QStringLiteral("overwrite"));
        journal.clear();
        const auto report =
            provider->extractWithReport(QString{}, target, optionsFor(ExtractConflictPolicy::Overwrite));
        QVERIFY2(report.has_value(), qPrintable(report ? QString{} : report.error()));
        QCOMPARE(report->entriesReplaced, std::uint64_t{1});
        QCOMPARE(readWholeFile(target + QStringLiteral("/file.txt")), QByteArrayLiteral("archive"));
        QCOMPARE(journal.size(), qsizetype{1});
        QVERIFY(journal.first().kind == ExtractJournalEntry::Kind::Replaced);
        QCOMPARE(journal.first().path, target + QStringLiteral("/file.txt"));
        QVERIFY(journal.first().backupPath.startsWith(target + QStringLiteral("/file.txt.fcundo-")));
        QCOMPARE(readWholeFile(journal.first().backupPath), QByteArrayLiteral("disk"));
    }

    // Skip: the existing entry is left alone and counted as skipped.
    {
        const QString target = prepareTarget(QStringLiteral("skip"));
        journal.clear();
        const auto report = provider->extractWithReport(QString{}, target, optionsFor(ExtractConflictPolicy::Skip));
        QVERIFY2(report.has_value(), qPrintable(report ? QString{} : report.error()));
        QCOMPARE(report->entriesSkipped, std::uint64_t{1});
        QCOMPARE(report->entriesReplaced, std::uint64_t{0});
        QCOMPARE(readWholeFile(target + QStringLiteral("/file.txt")), QByteArrayLiteral("disk"));
        QVERIFY(journal.isEmpty());
    }

    // AutoRename: the archive entry lands in "file (2).txt".
    {
        const QString target = prepareTarget(QStringLiteral("rename"));
        journal.clear();
        const auto report =
            provider->extractWithReport(QString{}, target, optionsFor(ExtractConflictPolicy::AutoRename));
        QVERIFY2(report.has_value(), qPrintable(report ? QString{} : report.error()));
        QCOMPARE(readWholeFile(target + QStringLiteral("/file.txt")), QByteArrayLiteral("disk"));
        QCOMPARE(readWholeFile(target + QStringLiteral("/file (2).txt")), QByteArrayLiteral("archive"));
        QCOMPARE(journal.size(), qsizetype{1});
        QVERIFY(journal.first().kind == ExtractJournalEntry::Kind::Created);
        QCOMPARE(journal.first().path, target + QStringLiteral("/file (2).txt"));
        QVERIFY(!journal.first().isDirectory);
    }

    // Refuse: extraction fails and the existing file is untouched.
    {
        const QString target = prepareTarget(QStringLiteral("refuse"));
        const auto report =
            provider->extractWithReport(QString{}, target, optionsFor(ExtractConflictPolicy::Refuse));
        QVERIFY(!report.has_value());
        QCOMPARE(readWholeFile(target + QStringLiteral("/file.txt")), QByteArrayLiteral("disk"));
    }
}

void FpfsTest::extractJournalCreatedEntries()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString sourceDir = makeSourceTree(temp.path());
    const QString archivePath = temp.path() + QStringLiteral("/journal.zip");
    CreateArchiveOptions createOptions;
    createOptions.format = CreateArchiveOptions::Format::Zip;
    const auto created = ArchiveProvider::createArchive(archivePath, {sourceDir}, createOptions);
    QVERIFY2(created.has_value(), qPrintable(created ? QString{} : created.error()));
    auto opened = ArchiveProvider::open(archivePath);
    QVERIFY2(opened.has_value(), qPrintable(opened ? QString{} : opened.error()));
    const std::shared_ptr<ArchiveProvider> provider = *opened;

    const QString target = temp.path() + QStringLiteral("/journal-target");
    QList<ExtractJournalEntry> journal;
    ExtractOptions options;
    options.journal = [&journal](const ExtractJournalEntry& entry) { journal.append(entry); };

    const auto report = provider->extractWithReport(QString{}, target, options);
    QVERIFY2(report.has_value(), qPrintable(report ? QString{} : report.error()));
    QCOMPARE(report->entriesReplaced, std::uint64_t{0});

    QStringList createdDirectories;
    QStringList createdFiles;
    for (const ExtractJournalEntry& entry : journal) {
        QVERIFY(entry.kind == ExtractJournalEntry::Kind::Created);
        if (entry.isDirectory) {
            createdDirectories.append(entry.path);
        } else {
            createdFiles.append(entry.path);
        }
    }
    // Every missing ancestor is journaled exactly once, top-down; the
    // extraction root itself never is.
    QCOMPARE(createdDirectories.count(target + QStringLiteral("/src")), qsizetype{1});
    QCOMPARE(createdDirectories.count(target + QStringLiteral("/src/sub")), qsizetype{1});
    QVERIFY(!createdDirectories.contains(target));
    QVERIFY(createdFiles.contains(target + QStringLiteral("/src/root.txt")));
    QVERIFY(createdFiles.contains(target + QStringLiteral("/src/sub/nested.txt")));
    QCOMPARE(createdDirectories.size() + createdFiles.size(), journal.size());

    // Extracting the same archive again merges the existing directories:
    // they are not created (or counted) twice.
    journal.clear();
    const auto merged = provider->extractWithReport(QString{}, target, options);
    QVERIFY2(merged.has_value(), qPrintable(merged ? QString{} : merged.error()));
    QCOMPARE(merged->directoriesCreated, std::uint64_t{0});
    for (const ExtractJournalEntry& entry : journal) {
        QVERIFY(!entry.isDirectory);
        QVERIFY(entry.kind == ExtractJournalEntry::Kind::Replaced);
    }
    QCOMPARE(merged->entriesReplaced, std::uint64_t{2});
}

void FpfsTest::extractCancelRestoresReplacedEntry()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString sourceDir = temp.path() + QStringLiteral("/cancel-src");
    QVERIFY(QDir().mkpath(sourceDir));
    QVERIFY(writeTextFile(sourceDir + QStringLiteral("/big.bin"), QByteArray(256 * 1024, 'z')));
    const QString archivePath = temp.path() + QStringLiteral("/cancel.zip");
    CreateArchiveOptions createOptions;
    createOptions.format = CreateArchiveOptions::Format::Zip;
    createOptions.compressionLevel = 0;
    const auto created =
        ArchiveProvider::createArchive(archivePath, {sourceDir + QStringLiteral("/big.bin")}, createOptions);
    QVERIFY2(created.has_value(), qPrintable(created ? QString{} : created.error()));
    auto opened = ArchiveProvider::open(archivePath);
    QVERIFY2(opened.has_value(), qPrintable(opened ? QString{} : opened.error()));
    const std::shared_ptr<ArchiveProvider> provider = *opened;

    const QString target = temp.path() + QStringLiteral("/cancel-target");
    QVERIFY(QDir().mkpath(target));
    QVERIFY(writeTextFile(target + QStringLiteral("/big.bin"), QByteArrayLiteral("old")));

    CancelSource cancelSource;
    QList<ExtractJournalEntry> journal;
    ExtractOptions options;
    options.cancel = cancelSource.token();
    options.chunkSizeBytes = 4096;
    options.progress = [&cancelSource](const ArchiveProgress& progress) {
        if (progress.bytesDone > 0) {
            cancelSource.cancel();
        }
    };
    options.journal = [&journal](const ExtractJournalEntry& entry) { journal.append(entry); };

    const auto report = provider->extractWithReport(QString{}, target, options);
    QVERIFY(!report.has_value());
    QVERIFY2(report.error().contains(QStringLiteral("cancel"), Qt::CaseInsensitive),
             qPrintable(report.error()));

    // The partial output is gone and the overwritten file is back.
    QCOMPARE(readWholeFile(target + QStringLiteral("/big.bin")), QByteArrayLiteral("old"));
    QCOMPARE(journal.size(), qsizetype{2});
    QVERIFY(journal.at(0).kind == ExtractJournalEntry::Kind::Replaced);
    QVERIFY(journal.at(1).kind == ExtractJournalEntry::Kind::Restored);
    QCOMPARE(journal.at(1).path, journal.at(0).path);
    QVERIFY(!QFileInfo::exists(journal.at(0).backupPath));
}

void FpfsTest::extractRefusesJunctionAncestor()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString sourceDir = makeSourceTree(temp.path());
    const QString archivePath = temp.path() + QStringLiteral("/junction.zip");
    CreateArchiveOptions createOptions;
    createOptions.format = CreateArchiveOptions::Format::Zip;
    const auto created = ArchiveProvider::createArchive(archivePath, {sourceDir}, createOptions);
    QVERIFY2(created.has_value(), qPrintable(created ? QString{} : created.error()));
    auto opened = ArchiveProvider::open(archivePath);
    QVERIFY2(opened.has_value(), qPrintable(opened ? QString{} : opened.error()));
    const std::shared_ptr<ArchiveProvider> provider = *opened;

    const QString target = temp.path() + QStringLiteral("/junction-target");
    const QString outside = temp.path() + QStringLiteral("/junction-outside");
    QVERIFY(QDir().mkpath(target + QStringLiteral("/src")));
    QVERIFY(QDir().mkpath(outside));
    const QString junction = target + QStringLiteral("/src/sub");
    if (QProcess::execute(QStringLiteral("cmd"),
                          {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
                           QDir::toNativeSeparators(junction), QDir::toNativeSeparators(outside)}) != 0)
    {
        QSKIP("cannot create a junction in this session (mklink /J failed)");
    }

    const auto report = [&] {
        ExtractOptions options;
        options.conflictPolicy = ExtractConflictPolicy::Skip; // keep the junction in place
        return provider->extractWithReport(QString{}, target, options);
    }();
    // Remove the junction itself before QTemporaryDir cleans up.
    QProcess::execute(QStringLiteral("cmd"),
                      {QStringLiteral("/c"), QStringLiteral("rmdir"), QDir::toNativeSeparators(junction)});
    QVERIFY2(report.has_value(), qPrintable(report ? QString{} : report.error()));
    // The entry under the junction must not land outside the target; the
    // sibling entry through a real directory still extracts normally.
    QVERIFY(!QFileInfo::exists(outside + QStringLiteral("/nested.txt")));
    QCOMPARE(readWholeFile(target + QStringLiteral("/src/root.txt")), QByteArrayLiteral("hello archive"));
    bool sawWarning = false;
    for (const ArchiveWarning& warning : report->warnings)
    {
        if (warning.reason.contains(QStringLiteral("junction"), Qt::CaseInsensitive))
        {
            sawWarning = true;
        }
    }
    QVERIFY(sawWarning);
}

void FpfsTest::archiveEditRoundTrip()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString sourceDir = makeSourceTree(temp.path());

    const QString extraPath = temp.path() + QStringLiteral("/extra.txt");
    QVERIFY(writeTextFile(extraPath, QByteArrayLiteral("extra payload")));
    const QString replacementDir = temp.path() + QStringLiteral("/repl");
    QVERIFY(QDir().mkpath(replacementDir));
    const QString replacementPath = replacementDir + QStringLiteral("/extra.txt");
    QVERIFY(writeTextFile(replacementPath, QByteArrayLiteral("extra payload v2")));

    const auto filePathsOf = [](const ArchiveProvider& provider) {
        QStringList paths;
        for (const ArchiveEntry& entry : provider.entries())
        {
            if (!entry.isDirectory)
            {
                paths.append(entry.path);
            }
        }
        return paths;
    };

    for (const auto& testCase : {std::pair{CreateArchiveOptions::Format::Zip, QStringLiteral("edit.zip")},
                                 std::pair{CreateArchiveOptions::Format::Tar, QStringLiteral("edit.tar")}})
    {
        const QString archivePath = temp.path() + u'/' + testCase.second;
        CreateArchiveOptions options;
        options.format = testCase.first;
        QVERIFY(ArchiveProvider::createArchive(archivePath, {sourceDir}, options).has_value());

        // addFiles: a new root-level entry appears, the originals stay intact.
        const auto added = ArchiveProvider::addFiles(archivePath, {extraPath});
        QVERIFY2(added.has_value(),
                 qPrintable(testCase.second + QStringLiteral(": addFiles: ")
                            + (added ? QString{} : added.error())));
        {
            auto opened = ArchiveProvider::open(archivePath);
            QVERIFY(opened.has_value());
            const auto extraData = (*opened)->readFile(QStringLiteral("extra.txt"));
            QVERIFY2(extraData.has_value(), qPrintable(extraData ? QString{} : extraData.error()));
            QCOMPARE(*extraData, QByteArrayLiteral("extra payload"));
            const auto rootData = (*opened)->readFile(QStringLiteral("src/root.txt"));
            QVERIFY(rootData.has_value());
            QCOMPARE(*rootData, QByteArrayLiteral("hello archive"));
        }

        // addFiles again with the same leaf name replaces the root entry.
        const auto replaced = ArchiveProvider::addFiles(archivePath, {replacementPath});
        QVERIFY2(replaced.has_value(),
                 qPrintable(testCase.second + QStringLiteral(": addFiles replace: ")
                            + (replaced ? QString{} : replaced.error())));
        {
            auto opened = ArchiveProvider::open(archivePath);
            QVERIFY(opened.has_value());
            const auto extraData = (*opened)->readFile(QStringLiteral("extra.txt"));
            QVERIFY(extraData.has_value());
            QCOMPARE(*extraData, QByteArrayLiteral("extra payload v2"));
        }

        // Renaming onto an existing entry is refused and leaves the
        // archive untouched.
        QVERIFY(!ArchiveProvider::renameEntry(archivePath, QStringLiteral("extra.txt"),
                                              QStringLiteral("src/root.txt"))
                     .has_value());

        // renameEntry into a new subfolder.
        const auto renamed = ArchiveProvider::renameEntry(archivePath, QStringLiteral("extra.txt"),
                                                          QStringLiteral("moved/extra.txt"));
        QVERIFY2(renamed.has_value(),
                 qPrintable(testCase.second + QStringLiteral(": renameEntry: ")
                            + (renamed ? QString{} : renamed.error())));
        {
            auto opened = ArchiveProvider::open(archivePath);
            QVERIFY(opened.has_value());
            QVERIFY(!filePathsOf(**opened).contains(QStringLiteral("extra.txt")));
            const auto movedData = (*opened)->readFile(QStringLiteral("moved/extra.txt"));
            QVERIFY2(movedData.has_value(), qPrintable(movedData ? QString{} : movedData.error()));
            QCOMPARE(*movedData, QByteArrayLiteral("extra payload v2"));
            QVERIFY((*opened)->verify().has_value());
        }

        // Deleting a missing entry is refused.
        QVERIFY(!ArchiveProvider::deleteEntries(archivePath, {QStringLiteral("nosuchfile.txt")}).has_value());

        // deleteEntries removes the renamed entry; everything else survives.
        const auto deleted = ArchiveProvider::deleteEntries(archivePath, {QStringLiteral("moved/extra.txt")});
        QVERIFY2(deleted.has_value(),
                 qPrintable(testCase.second + QStringLiteral(": deleteEntries: ")
                            + (deleted ? QString{} : deleted.error())));
        auto opened = ArchiveProvider::open(archivePath);
        QVERIFY(opened.has_value());
        const std::shared_ptr<ArchiveProvider> provider = *opened;
        QVERIFY(!filePathsOf(*provider).contains(QStringLiteral("moved/extra.txt")));
        const ArchiveEntry* root = findEntry(*provider, QStringLiteral("root.txt"));
        QVERIFY(root != nullptr);
        const auto rootData = provider->readFile(root->path);
        QVERIFY(rootData.has_value());
        QCOMPARE(*rootData, QByteArrayLiteral("hello archive"));
        const ArchiveEntry* nested = findEntry(*provider, QStringLiteral("nested.txt"));
        QVERIFY(nested != nullptr);
        const auto nestedData = provider->readFile(nested->path);
        QVERIFY(nestedData.has_value());
        QCOMPARE(*nestedData, QByteArrayLiteral("nested payload 123"));
        QVERIFY(provider->verify().has_value());
    }
}

void FpfsTest::streamedReadsMatchReadFile()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());

    QByteArray payload(200 * 1024 + 123, '\0');
    for (qsizetype index = 0; index < payload.size(); ++index)
    {
        payload[index] = static_cast<char>(index % 251);
    }
    const QString sourceDir = temp.path() + QStringLiteral("/src");
    QVERIFY(QDir().mkpath(sourceDir));
    QVERIFY(writeTextFile(sourceDir + QStringLiteral("/payload.bin"), payload));

    for (const auto& testCase : {std::pair{CreateArchiveOptions::Format::Zip, QStringLiteral("stream.zip")},
                                 std::pair{CreateArchiveOptions::Format::Tar, QStringLiteral("stream.tar")}})
    {
        const QString archivePath = temp.path() + u'/' + testCase.second;
        CreateArchiveOptions options;
        options.format = testCase.first;
        QVERIFY(ArchiveProvider::createArchive(archivePath, {sourceDir}, options).has_value());

        auto opened = ArchiveProvider::open(archivePath);
        QVERIFY2(opened.has_value(),
                 qPrintable(testCase.second + QStringLiteral(": ")
                            + (opened ? QString{} : opened.error())));
        const std::shared_ptr<ArchiveProvider> provider = *opened;
        const ArchiveEntry* entry = findEntry(*provider, QStringLiteral("payload.bin"));
        QVERIFY(entry != nullptr);
        const QString innerPath = entry->path;

        const auto whole = provider->readFile(innerPath);
        QVERIFY(whole.has_value());
        QCOMPARE(*whole, payload);

        // Streaming in small chunks concatenates to exactly readFile().
        QByteArray streamed;
        int chunkCount = 0;
        const auto streamResult = provider->streamFile(
            innerPath,
            [&streamed, &chunkCount](const QByteArray& chunk) -> std::expected<void, QString> {
                streamed.append(chunk);
                ++chunkCount;
                return {};
            },
            {}, 0, -1, 8192);
        QVERIFY2(streamResult.has_value(),
                 qPrintable(streamResult ? QString{} : streamResult.error()));
        QVERIFY2(chunkCount > 1, "entry must arrive in more than one chunk at 8 KiB");
        QCOMPARE(streamed, payload);

        // A ranged stream yields exactly the requested slice.
        QByteArray rangedStream;
        const auto rangedResult = provider->streamFile(
            innerPath,
            [&rangedStream](const QByteArray& chunk) -> std::expected<void, QString> {
                rangedStream.append(chunk);
                return {};
            },
            {}, 100000, 12345, 4096);
        QVERIFY(rangedResult.has_value());
        QCOMPARE(rangedStream, payload.mid(100000, 12345));

        // readRange: interior slice, tail clamped to the entry end, and an
        // offset past the end is an error.
        const auto interior = provider->readRange(innerPath, 1000, 5000);
        QVERIFY(interior.has_value());
        QCOMPARE(*interior, payload.mid(1000, 5000));

        const auto tail = provider->readRange(innerPath,
                                              static_cast<std::uint64_t>(payload.size() - 10), 5000);
        QVERIFY(tail.has_value());
        QCOMPARE(*tail, payload.right(10));

        QVERIFY(!provider->readRange(innerPath, static_cast<std::uint64_t>(payload.size()) + 1, 10).has_value());
    }
}

void FpfsTest::multiVolumeZipOpens()
{
    // The provider has no split-ZIP creation API (volumeSizeBytes only
    // routes 7Z creation through 7z.exe), so the fixture set is built with
    // 7z.exe directly, like the other external-tool fixtures above. A
    // stored (level 0), ~200 KiB incompressible payload split at 48 KiB
    // must produce several "vol.zip.001"-style volumes.
    const QString sevenZip = find7z();
    if (sevenZip.isEmpty())
    {
        QSKIP("7z.exe not available to create a multi-volume ZIP fixture "
              "(ArchiveProvider cannot write split ZIP sets itself)");
    }
    QVERIFY(ArchiveProvider::isSupportedArchive(QStringLiteral("vol.zip.001")));

    QTemporaryDir temp;
    QVERIFY(temp.isValid());

    QByteArray payload;
    payload.resize(200 * 1024);
    quint32 state = 0x12345678u;
    for (qsizetype index = 0; index < payload.size(); ++index)
    {
        state = state * 1664525u + 1013904223u;
        payload[index] = static_cast<char>((state >> 24) & 0xFFu);
    }
    const QString sourcePath = temp.path() + QStringLiteral("/payload.bin");
    QVERIFY(writeTextFile(sourcePath, payload));

    const QString archivePath = temp.path() + QStringLiteral("/vol.zip");
    QVERIFY2(run7z(sevenZip,
                   {QStringLiteral("a"), QStringLiteral("-tzip"), QStringLiteral("-mx=0"),
                    QStringLiteral("-v48k"), archivePath, sourcePath}),
             "7z could not create the split ZIP fixture");
    const QString firstVolume = archivePath + QStringLiteral(".001");
    QVERIFY(QFileInfo::exists(firstVolume));
    QVERIFY(QFileInfo::exists(archivePath + QStringLiteral(".002")));

    auto opened = ArchiveProvider::open(firstVolume);
    QVERIFY2(opened.has_value(), qPrintable(opened ? QString{} : opened.error()));
    const std::shared_ptr<ArchiveProvider> provider = *opened;
    QVERIFY(provider->info().isMultiVolume);
    QVERIFY(provider->info().volumePaths.size() >= 2);

    const ArchiveEntry* entry = findEntry(*provider, QStringLiteral("payload.bin"));
    QVERIFY(entry != nullptr);
    const auto data = provider->readFile(entry->path);
    QVERIFY2(data.has_value(), qPrintable(data ? QString{} : data.error()));
    QCOMPARE(*data, payload);
    QVERIFY(provider->verify().has_value());
}

void FpfsTest::createArchiveStagesTempAndKeepsTarget()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString sourceDir = makeSourceTree(temp.path());
    const auto tempLeftovers = [&temp] {
        return QDir(temp.path()).entryList(QStringList{QStringLiteral("*fctmp-*")},
                                           QDir::Files | QDir::Hidden | QDir::System);
    };

    // 1. An existing file at the target is refused and left byte-for-byte
    // intact; staging never touches it.
    CreateArchiveOptions zipOptions;
    zipOptions.format = CreateArchiveOptions::Format::Zip;
    const QString existingPath = temp.path() + QStringLiteral("/existing.zip");
    QVERIFY(writeTextFile(existingPath, QByteArrayLiteral("precious archive bytes")));
    const auto refused = ArchiveProvider::createArchive(existingPath, {sourceDir}, zipOptions);
    QVERIFY(!refused.has_value());
    QVERIFY2(refused.error().contains(QStringLiteral("already exists"), Qt::CaseInsensitive),
             qPrintable(refused.error()));
    QCOMPARE(readWholeFile(existingPath), QByteArrayLiteral("precious archive bytes"));
    QVERIFY2(tempLeftovers().isEmpty(), qPrintable(tempLeftovers().join(u',')));

    // 2. A successful creation publishes the finished archive under the final
    // name and leaves no staging sibling behind.
    const QString zipPath = temp.path() + QStringLiteral("/fresh.zip");
    const auto created = ArchiveProvider::createArchive(zipPath, {sourceDir}, zipOptions);
    QVERIFY2(created.has_value(), qPrintable(created ? QString{} : created.error()));
    QVERIFY(QFileInfo::exists(zipPath));
    QVERIFY2(tempLeftovers().isEmpty(), qPrintable(tempLeftovers().join(u',')));
    {
        auto opened = ArchiveProvider::open(zipPath);
        QVERIFY2(opened.has_value(), qPrintable(opened ? QString{} : opened.error()));
        const auto rootData = (*opened)->readFile(QStringLiteral("src/root.txt"));
        QVERIFY2(rootData.has_value(), qPrintable(rootData ? QString{} : rootData.error()));
        QCOMPARE(*rootData, QByteArrayLiteral("hello archive"));
    }

    // 3. A failing creation (missing source) leaves neither the target nor a
    // staging sibling.
    const QString failedPath = temp.path() + QStringLiteral("/missing-source.zip");
    const auto failed =
        ArchiveProvider::createArchive(failedPath, {temp.path() + QStringLiteral("/does-not-exist")}, zipOptions);
    QVERIFY(!failed.has_value());
    QVERIFY(!QFileInfo::exists(failedPath));
    QVERIFY2(tempLeftovers().isEmpty(), qPrintable(tempLeftovers().join(u',')));

    // 4. A verification failure (gzip payload written into a ".zip" name, so
    // reopening as ZIP fails) removes the staged file and never publishes it.
    Settings& settings = Settings::instance();
    settings.initialize();
    const QString verifyKey = QStringLiteral("archives/verifyAfterCreate");
    const QVariant previousVerify = settings.value(verifyKey);
    struct RestoreGuard
    {
        Settings& settings;
        QString key;
        QVariant previous;
        bool hadPrevious;

        ~RestoreGuard()
        {
            if (hadPrevious)
            {
                settings.setValue(key, previous);
            }
            else
            {
                settings.remove(key);
            }
            settings.sync();
        }
    } restoreGuard{settings, verifyKey, previousVerify, previousVerify.isValid()};
    Q_UNUSED(restoreGuard);
    settings.setValue(verifyKey, true);
    settings.sync();

    const QString mismatchPath = temp.path() + QStringLiteral("/mismatch.zip");
    CreateArchiveOptions mismatchOptions;
    mismatchOptions.format = CreateArchiveOptions::Format::TarGz;
    const auto mismatch = ArchiveProvider::createArchive(mismatchPath, {sourceDir}, mismatchOptions);
    QVERIFY(!mismatch.has_value());
    QVERIFY(!QFileInfo::exists(mismatchPath));
    QVERIFY2(tempLeftovers().isEmpty(), qPrintable(tempLeftovers().join(u',')));
}

void FpfsTest::removeTreeQuietDoesNotFollowJunctions()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString tree = temp.path() + QStringLiteral("/tree");
    const QString external = temp.path() + QStringLiteral("/external");
    QVERIFY(QDir().mkpath(tree));
    QVERIFY(QDir().mkpath(external));
    QVERIFY(writeTextFile(tree + QStringLiteral("/inside.txt"), QByteArrayLiteral("delete me")));
    QVERIFY(writeTextFile(external + QStringLiteral("/precious.txt"), QByteArrayLiteral("keep me")));

    const QString junction = tree + QStringLiteral("/link");
    if (QProcess::execute(QStringLiteral("cmd"),
                          {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
                           QDir::toNativeSeparators(junction), QDir::toNativeSeparators(external)}) != 0)
    {
        QSKIP("cannot create a junction in this session (mklink /J failed)");
    }
    QVERIFY(QFileInfo::exists(junction + QStringLiteral("/precious.txt")));

    fc::detail::removeTreeQuiet(tree);

    QVERIFY2(!QFileInfo::exists(tree), "the tree and the junction entry must be removed");
    QVERIFY2(QFileInfo::exists(external + QStringLiteral("/precious.txt")),
             "removeTreeQuiet followed the junction and deleted content outside the tree");
    QCOMPARE(readWholeFile(external + QStringLiteral("/precious.txt")), QByteArrayLiteral("keep me"));
}

void FpfsTest::extractOverwriteHandlesLongBackupPath()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString sourceDir = temp.path() + QStringLiteral("/long-src");
    QVERIFY(QDir().mkpath(sourceDir));
    QVERIFY(writeTextFile(sourceDir + QStringLiteral("/file.txt"), QByteArrayLiteral("archive")));
    const QString archivePath = temp.path() + QStringLiteral("/long.zip");
    CreateArchiveOptions createOptions;
    createOptions.format = CreateArchiveOptions::Format::Zip;
    const auto created =
        ArchiveProvider::createArchive(archivePath, {sourceDir + QStringLiteral("/file.txt")}, createOptions);
    QVERIFY2(created.has_value(), qPrintable(created ? QString{} : created.error()));
    auto opened = ArchiveProvider::open(archivePath);
    QVERIFY2(opened.has_value(), qPrintable(opened ? QString{} : opened.error()));
    const std::shared_ptr<ArchiveProvider> provider = *opened;

    // A target directory whose file path sits just under MAX_PATH (250 chars):
    // the ".fcundo-<uuid>" backup name derived from it is far past MAX_PATH
    // and only reachable through toWin32Path().
    QString longDir = temp.path();
    const QString longFileName = QStringLiteral("/file.txt");
    if (longDir.size() + longFileName.size() > 258)
    {
        QSKIP("temporary directory path is already too long to sit just under MAX_PATH");
    }
    while (longDir.size() + longFileName.size() < 250)
    {
        const qsizetype gap = 250 - (longDir.size() + longFileName.size());
        if (gap <= 1)
        {
            break;
        }
        const qsizetype component = gap - 1 < 40 ? gap - 1 : 40;
        if (component < 2)
        {
            break;
        }
        longDir += QLatin1Char('/');
        longDir += QString(component - 1, QLatin1Char('x'));
    }
    const QString longFile = longDir + longFileName;
    QVERIFY2(longFile.size() >= 240 && longFile.size() <= 258, qPrintable(QString::number(longFile.size())));
    QVERIFY(QDir().mkpath(longDir));
    QVERIFY(writeTextFile(longFile, QByteArrayLiteral("old")));
    // Cleans long-path files/backups before QTemporaryDir tears the root down.
    struct LongPathCleanupGuard
    {
        QString directory;
        ~LongPathCleanupGuard() { fc::detail::removeTreeQuiet(directory); }
    } cleanupGuard{longDir};

    QList<ExtractJournalEntry> journal;
    ExtractOptions options;
    options.conflictPolicy = ExtractConflictPolicy::Overwrite;
    options.journal = [&journal](const ExtractJournalEntry& entry) { journal.append(entry); };
    const auto report = provider->extractWithReport(QString{}, longDir, options);
    QVERIFY2(report.has_value(), qPrintable(report ? QString{} : report.error()));
    QCOMPARE(readWholeFile(longFile), QByteArrayLiteral("archive"));
    QCOMPARE(journal.size(), qsizetype{1});
    QVERIFY(journal.first().kind == ExtractJournalEntry::Kind::Replaced);
    const QString backupPath = journal.first().backupPath;
    QVERIFY(backupPath.startsWith(longFile + QStringLiteral(".fcundo-")));
    QVERIFY(backupPath.size() > 260);
    {
        QFile backupFile(fc::toWin32Path(backupPath));
        QVERIFY2(backupFile.open(QIODevice::ReadOnly), qPrintable(backupPath));
        QCOMPARE(backupFile.readAll(), QByteArrayLiteral("old"));
    }

    // Cancelled overwrite: rollback must delete the partial long-path output
    // and restore the long-path backup.
    const QString bigSource = temp.path() + QStringLiteral("/big.bin");
    QVERIFY(writeTextFile(bigSource, QByteArray(256 * 1024, 'z')));
    const QString bigArchive = temp.path() + QStringLiteral("/big.zip");
    CreateArchiveOptions bigOptions;
    bigOptions.format = CreateArchiveOptions::Format::Zip;
    bigOptions.compressionLevel = 0;
    const auto bigCreated = ArchiveProvider::createArchive(bigArchive, {bigSource}, bigOptions);
    QVERIFY2(bigCreated.has_value(), qPrintable(bigCreated ? QString{} : bigCreated.error()));
    auto bigOpened = ArchiveProvider::open(bigArchive);
    QVERIFY2(bigOpened.has_value(), qPrintable(bigOpened ? QString{} : bigOpened.error()));
    const std::shared_ptr<ArchiveProvider> bigProvider = *bigOpened;

    const QString longBigFile = longDir + QStringLiteral("/big.bin");
    QVERIFY(writeTextFile(longBigFile, QByteArrayLiteral("old")));
    journal.clear();
    CancelSource cancelSource;
    ExtractOptions cancelOptions;
    cancelOptions.conflictPolicy = ExtractConflictPolicy::Overwrite;
    cancelOptions.cancel = cancelSource.token();
    cancelOptions.chunkSizeBytes = 4096;
    cancelOptions.progress = [&cancelSource](const ArchiveProgress& progress) {
        if (progress.bytesDone > 0)
        {
            cancelSource.cancel();
        }
    };
    cancelOptions.journal = [&journal](const ExtractJournalEntry& entry) { journal.append(entry); };
    const auto cancelled = bigProvider->extractWithReport(QString{}, longDir, cancelOptions);
    QVERIFY(!cancelled.has_value());
    QVERIFY2(cancelled.error().contains(QStringLiteral("cancel"), Qt::CaseInsensitive),
             qPrintable(cancelled.error()));
    QCOMPARE(readWholeFile(longBigFile), QByteArrayLiteral("old"));
    QCOMPARE(journal.size(), qsizetype{2});
    QVERIFY(journal.at(0).kind == ExtractJournalEntry::Kind::Replaced);
    QVERIFY(journal.at(1).kind == ExtractJournalEntry::Kind::Restored);
    QCOMPARE(journal.at(1).path, longBigFile);
}

QTEST_GUILESS_MAIN(FpfsTest)
#include "tst_fpfs.moc"
