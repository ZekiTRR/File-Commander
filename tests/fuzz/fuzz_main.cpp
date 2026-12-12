// Parser fuzz harness: feeds (possibly malformed) files to the PE inspector
// and the archive provider and reports success per file. A crash (ASan
// report, access violation, uncaught exception) aborts the process - that
// non-zero exit is the signal scripts/triage look for, so parser *errors*
// (std::expected failures, partial results) are deliberately NOT failures.
//
// Usage:
//   fuzz_parsers <target> <file> [file...]
//   fuzz_parsers --one <target> <file>     (single file; used by fuzz.ps1)
//   fuzz_parsers --gen-seeds <dir>         (write seed corpus + mutations)
//   fuzz_parsers --help
//
// Targets: pe | cab | iso | gzip | archive | archive:<ext>   (archive default: zip)
//
// Each input (max 64 MiB; larger files are SKIPped) is copied to a temp file
// with the suffix the format expects, then parsed: pe via
// fc::win::inspectPeFile(), the rest via fc::ArchiveProvider::open() +
// readFile() of every entry + verify().

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QTemporaryFile>

#include <fcwin/PeInspector.h>
#include <fpfs/ArchiveProvider.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

constexpr qint64 kMaxInputBytes = 64LL * 1024 * 1024;

void printUsage(FILE* out)
{
    std::fprintf(out,
                 "Usage:\n"
                 "  fuzz_parsers <target> <file> [file...]\n"
                 "  fuzz_parsers --one <target> <file>\n"
                 "  fuzz_parsers --gen-seeds <dir>\n"
                 "  fuzz_parsers --help\n"
                 "\n"
                 "Targets: pe | cab | iso | gzip | archive | archive:<ext>\n"
                 "         (archive default extension: zip; e.g. archive:7z)\n"
                 "Prints \"OK <file>\" per processed file, \"SKIP <file>\" for\n"
                 "inputs over the 64 MiB cap. A crash aborts the process.\n");
}

// ---------------------------------------------------------------- targets

struct Target
{
    enum class Kind { Pe, Cab, Iso, Gzip, Archive };
    Kind kind = Kind::Pe;
    QString ext; // archive only: suffix without dot, lowercase (default "zip")
};

bool parseTarget(const QString& raw, Target& target, QString& error)
{
    const QString lower = raw.toLower();
    if (lower == QStringLiteral("pe"))
    {
        target.kind = Target::Kind::Pe;
        return true;
    }
    if (lower == QStringLiteral("cab"))
    {
        target.kind = Target::Kind::Cab;
        return true;
    }
    if (lower == QStringLiteral("iso"))
    {
        target.kind = Target::Kind::Iso;
        return true;
    }
    if (lower == QStringLiteral("gzip") || lower == QStringLiteral("gz"))
    {
        target.kind = Target::Kind::Gzip;
        return true;
    }
    if (lower == QStringLiteral("archive"))
    {
        target.kind = Target::Kind::Archive;
        target.ext = QStringLiteral("zip");
        return true;
    }
    if (lower.startsWith(QStringLiteral("archive:")))
    {
        QString ext = lower.mid(QStringLiteral("archive:").size());
        if (ext.startsWith(QLatin1Char('.')))
            ext.remove(0, 1);
        bool valid = !ext.isEmpty() && ext.size() <= 16;
        for (const QChar c : ext)
        {
            if (!c.isLetterOrNumber())
                valid = false;
        }
        if (!valid)
        {
            error = QStringLiteral("bad archive extension in target: %1").arg(raw);
            return false;
        }
        target.kind = Target::Kind::Archive;
        target.ext = ext;
        return true;
    }
    error = QStringLiteral("unknown target: %1").arg(raw);
    return false;
}

bool writeTempFile(const QByteArray& bytes, QTemporaryFile& tmp, QString& path)
{
    if (!tmp.open())
        return false;
    if (!bytes.isEmpty() && tmp.write(bytes) != bytes.size())
        return false;
    tmp.close();
    path = tmp.fileName();
    return QFileInfo::exists(path);
}

void runArchivePath(const QString& path)
{
    auto opened = fc::ArchiveProvider::open(path);
    if (!opened)
        return; // rejection of malformed input is a pass, not a crash
    const auto provider = std::move(*opened);

    (void)provider->info();

    QStringList entryPaths;
    for (const auto& entry : provider->entries())
    {
        if (!entry.isDirectory)
            entryPaths.append(entry.path);
    }
    for (const QString& entryPath : entryPaths)
        (void)provider->readFile(entryPath);

    (void)provider->verify();
}

void runTarget(const Target& target, const QByteArray& bytes)
{
    QString suffix;
    switch (target.kind)
    {
    case Target::Kind::Pe: suffix = QStringLiteral(".bin"); break;
    case Target::Kind::Cab: suffix = QStringLiteral(".cab"); break;
    case Target::Kind::Iso: suffix = QStringLiteral(".iso"); break;
    case Target::Kind::Gzip: suffix = QStringLiteral(".gz"); break;
    case Target::Kind::Archive: suffix = QLatin1Char('.') + target.ext; break;
    }
    // QTemporaryFile takes its name template (with the suffix) in the ctor.
    QTemporaryFile tmp(QDir::temp().filePath(QStringLiteral("fuzz_parsers_XXXXXX") + suffix));
    QString path;
    if (!writeTempFile(bytes, tmp, path))
        return; // temp-dir failure is an environment problem, not parser input

    if (target.kind == Target::Kind::Pe)
    {
        (void)fc::win::inspectPeFile(path);
    }
    else
    {
        runArchivePath(path);
    }
    // `tmp` (auto-remove) is destroyed here, after the parse finished.
}

// ------------------------------------------------------------------- files

bool readWholeFile(const QString& path, QByteArray& out)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    out = file.readAll();
    return file.error() == QFileDevice::NoError;
}

enum class ProcessResult { Ok, Skipped, ReadError };

ProcessResult processOne(const Target& target, const QString& targetText, const QString& filePath)
{
    const QFileInfo info(filePath);
    if (!info.isFile())
    {
        std::fprintf(stderr, "ERROR cannot read %s\n", qPrintable(filePath));
        return ProcessResult::ReadError;
    }
    if (info.size() > kMaxInputBytes)
    {
        std::printf("SKIP %s (size %lld > 64 MiB cap)\n", qPrintable(filePath),
                    static_cast<long long>(info.size()));
        std::fflush(stdout);
        return ProcessResult::Skipped;
    }

    QByteArray bytes;
    if (!readWholeFile(filePath, bytes))
    {
        std::fprintf(stderr, "ERROR cannot read %s\n", qPrintable(filePath));
        return ProcessResult::ReadError;
    }

    try
    {
        runTarget(target, bytes);
    }
    catch (...)
    {
        // Intentional crash signal: report, flush, abort (never swallow).
        std::fprintf(stderr, "CRASH target=%s file=%s (exception from parser)\n",
                     qPrintable(targetText), qPrintable(filePath));
        std::fflush(stdout);
        std::fflush(stderr);
        std::abort();
    }

    std::printf("OK %s\n", qPrintable(filePath));
    std::fflush(stdout);
    return ProcessResult::Ok;
}

// ----------------------------------------------------------- seed generation

void putU16LE(QByteArray& bytes, qsizetype offset, quint16 value)
{
    bytes[offset] = static_cast<char>(value & 0xFFu);
    bytes[offset + 1] = static_cast<char>((value >> 8) & 0xFFu);
}

void putU32LE(QByteArray& bytes, qsizetype offset, quint32 value)
{
    bytes[offset] = static_cast<char>(value & 0xFFu);
    bytes[offset + 1] = static_cast<char>((value >> 8) & 0xFFu);
    bytes[offset + 2] = static_cast<char>((value >> 16) & 0xFFu);
    bytes[offset + 3] = static_cast<char>((value >> 24) & 0xFFu);
}

// MZ header with a garbage e_lfanew (0xFFFFFFF0) pointing far out of file.
QByteArray makePeSeedGarbageLfanew()
{
    QByteArray b(256, '\0');
    b[0] = 'M';
    b[1] = 'Z';
    putU16LE(b, 0x02, 0x0090); // lastPageBytes (any nonzero filler)
    putU16LE(b, 0x04, 0x0300); // pagesInFile
    putU32LE(b, 0x3C, 0xFFFFFFF0u); // e_lfanew: garbage
    return b;
}

// MZ + plausible PE signature/file header at 0x80, truncated optional header.
QByteArray makePeSeedTruncatedPe()
{
    QByteArray b(0xD8, '\0');
    b[0] = 'M';
    b[1] = 'Z';
    putU32LE(b, 0x3C, 0x80); // e_lfanew
    std::memcpy(b.data() + 0x80, "PE\0\0", 4);
    putU16LE(b, 0x84, 0x8664); // machine: AMD64
    putU16LE(b, 0x86, 0x7FFF); // numberOfSections: absurd
    putU32LE(b, 0x88, 0x5EEDF00D); // timeDateStamp
    putU16LE(b, 0x94, 0xFFFF); // sizeOfOptionalHeader: absurd
    putU16LE(b, 0x98, 0x20B); // optional header magic PE32+, then truncated
    return b;
}

// "MSCF" signature + first 12 bytes of CFHEADER, size fields garbage.
QByteArray makeCabSeedTruncated()
{
    QByteArray b(16, '\0');
    std::memcpy(b.data(), "MSCF", 4);
    putU32LE(b, 8, 0xFFFFFF00u); // cbCabinet
    putU32LE(b, 12, 0x7FFFFFFFu); // coffFiles
    return b;
}

// ISO9660 truncated primary volume descriptor: file starts at sector 16
// (byte 32768) with type 1 / "CD001", cut off after 256 of 2048 bytes.
QByteArray makeIsoSeedTruncatedPvd()
{
    QByteArray b(32768 + 256, '\0');
    const qsizetype pvd = 32768;
    b[pvd] = static_cast<char>(1); // PVD type
    std::memcpy(b.data() + pvd + 1, "CD001", 5);
    b[pvd + 6] = static_cast<char>(1); // version
    std::memcpy(b.data() + pvd + 8, "FUZZSEED", 8); // system identifier
    return b;
}

QByteArray makeZipSeedEmpty()
{
    // Minimal empty ZIP: lone End Of Central Directory record (22 bytes).
    QByteArray b("PK\x05\x06", 4);
    b.append(QByteArray(18, '\0'));
    return b;
}

QByteArray make7zSeedTruncated()
{
    // 7z signature header start (6-byte signature + version), then garbage.
    const unsigned char bytes[] = {0x37, 0x7A, 0xBC, 0xAF, 0x27, 0x1C, 0x00, 0x04,
                                   0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    return QByteArray(reinterpret_cast<const char*>(bytes), static_cast<qsizetype>(sizeof(bytes)));
}

QByteArray makeGzipSeedEmpty()
{
    // Valid empty gzip stream: 10-byte header, empty deflate block, CRC32=0, ISIZE=0.
    const unsigned char bytes[] = {0x1F, 0x8B, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03,
                                   0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    return QByteArray(reinterpret_cast<const char*>(bytes), static_cast<qsizetype>(sizeof(bytes)));
}

bool writeSeedFile(const QString& rootDir, const QString& subdir, const QString& name, const QByteArray& bytes)
{
    QDir().mkpath(rootDir + QLatin1Char('/') + subdir);
    const QString path = rootDir + QLatin1Char('/') + subdir + QLatin1Char('/') + name;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
    {
        std::fprintf(stderr, "ERROR cannot write seed %s\n", qPrintable(path));
        return false;
    }
    if (!bytes.isEmpty() && file.write(bytes) != bytes.size())
    {
        std::fprintf(stderr, "ERROR cannot write seed %s\n", qPrintable(path));
        return false;
    }
    file.close();
    std::printf("WROTE %s (%lld bytes)\n", qPrintable(path), static_cast<long long>(bytes.size()));
    return true;
}

// Fixed-seed splitmix64: deterministic on every platform/run.
class DeterministicRng
{
public:
    explicit DeterministicRng(std::uint64_t seed) : m_state(seed) {}

    std::uint64_t next()
    {
        std::uint64_t z = (m_state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }

    std::uint64_t below(std::uint64_t bound) { return bound == 0 ? 0 : next() % bound; }

private:
    std::uint64_t m_state;
};

QByteArray mutate(const QByteArray& base, int op, DeterministicRng& rng)
{
    QByteArray out = base;
    if (out.isEmpty())
    {
        // Mutating an empty seed: grow a plausible header stub full of noise.
        out = QByteArray("MSCF", 4);
        for (int i = 0; i < 32; ++i)
            out.append(static_cast<char>(rng.below(256)));
        return out;
    }

    switch (op % 5)
    {
    case 0: // bit flips
    {
        const int flips = 1 + static_cast<int>(rng.below(8));
        for (int i = 0; i < flips; ++i)
        {
            const qsizetype idx = static_cast<qsizetype>(rng.below(static_cast<std::uint64_t>(out.size())));
            out[idx] = static_cast<char>(static_cast<unsigned char>(out[idx]) ^ (1u << rng.below(8)));
        }
        break;
    }
    case 1: // byte overwrites
    {
        const int writes = 1 + static_cast<int>(rng.below(16));
        for (int i = 0; i < writes; ++i)
        {
            const qsizetype idx = static_cast<qsizetype>(rng.below(static_cast<std::uint64_t>(out.size())));
            out[idx] = static_cast<char>(rng.below(256));
        }
        break;
    }
    case 2: // truncate
    {
        const qsizetype keep = static_cast<qsizetype>(rng.below(static_cast<std::uint64_t>(out.size())));
        out.truncate(keep);
        break;
    }
    case 3: // extend with random bytes
    {
        const int extra = 1 + static_cast<int>(rng.below(64));
        for (int i = 0; i < extra; ++i)
            out.append(static_cast<char>(rng.below(256)));
        break;
    }
    default: // poke an extreme u32 at a random offset (length fields are the bait)
    {
        static constexpr std::uint32_t kValues[] = {0u, 1u, 0x7FFFFFFFu, 0xFFFFFFFFu, 0x10000u};
        const std::uint32_t value = kValues[rng.below(5)];
        if (out.size() >= 4)
        {
            const qsizetype idx =
                static_cast<qsizetype>(rng.below(static_cast<std::uint64_t>(out.size() - 3)));
            putU32LE(out, idx, value);
        }
        else
        {
            out = QByteArray(4, '\0');
            putU32LE(out, 0, value);
        }
        break;
    }
    }
    return out;
}

// Searches fixture locations relative to the executable (and the cwd) for the
// checked-in valid samples: tests/fixtures/rockridge.iso + cabspan/span1.cab.
// Build layout is <root>/build/<preset>/tests/fuzz/<exe>, so the source
// fixtures live at ../../../tests/fixtures from the exe directory; the other
// candidates cover running from the source tree or a copied binary.
QString findFixturesDir()
{
    const QString exeDir = QCoreApplication::applicationDirPath();
    const QStringList candidates = {
        exeDir + QStringLiteral("/../fixtures"),
        exeDir + QStringLiteral("/../../tests/fixtures"),
        exeDir + QStringLiteral("/../../../tests/fixtures"),
        exeDir + QStringLiteral("/../../../../tests/fixtures"),
        QDir::currentPath() + QStringLiteral("/tests/fixtures"),
        QDir::currentPath() + QStringLiteral("/../fixtures"),
    };
    for (const QString& candidate : candidates)
    {
        const QString clean = QDir::cleanPath(candidate);
        if (QFileInfo::exists(clean + QStringLiteral("/rockridge.iso")) ||
            QFileInfo::exists(clean + QStringLiteral("/cabspan/span1.cab")))
            return clean;
    }
    return {};
}

struct SeedBase
{
    QString subdir;
    QString fileName;
    QByteArray bytes;
};

bool genSeeds(const QString& dirArg)
{
    const QString rootDir = QFileInfo(dirArg).absoluteFilePath();
    QDir().mkpath(rootDir);

    std::vector<SeedBase> bases;
    const auto addBase = [&bases](const QString& subdir, const QString& fileName, const QByteArray& bytes) {
        bases.push_back({subdir, fileName, bytes});
    };

    addBase(QStringLiteral("pe"), QStringLiteral("seed1.bin"), makePeSeedGarbageLfanew());
    addBase(QStringLiteral("pe"), QStringLiteral("seed2.bin"), makePeSeedTruncatedPe());
    addBase(QStringLiteral("cab"), QStringLiteral("seed1.cab"), QByteArray()); // empty
    addBase(QStringLiteral("cab"), QStringLiteral("seed2.cab"), makeCabSeedTruncated());
    addBase(QStringLiteral("iso"), QStringLiteral("seed1.iso"), QByteArray(64 * 1024, '\0'));
    addBase(QStringLiteral("iso"), QStringLiteral("seed2.iso"), makeIsoSeedTruncatedPvd());
    addBase(QStringLiteral("archive"), QStringLiteral("seed1.zip"), makeZipSeedEmpty());
    addBase(QStringLiteral("archive"), QStringLiteral("seed2.7z"), make7zSeedTruncated());
    addBase(QStringLiteral("gzip"), QStringLiteral("seed1.gz"), makeGzipSeedEmpty());

    bool ok = true;
    for (const SeedBase& base : bases)
        ok = writeSeedFile(rootDir, base.subdir, base.fileName, base.bytes) && ok;

    const QString fixturesDir = findFixturesDir();
    if (!fixturesDir.isEmpty())
    {
        std::printf("FIXTURES %s\n", qPrintable(fixturesDir));
        QByteArray bytes;
        if (readWholeFile(fixturesDir + QStringLiteral("/rockridge.iso"), bytes))
        {
            addBase(QStringLiteral("iso"), QStringLiteral("valid-rockridge.iso"), bytes);
            ok = writeSeedFile(rootDir, QStringLiteral("iso"), QStringLiteral("valid-rockridge.iso"), bytes) && ok;
        }
        if (readWholeFile(fixturesDir + QStringLiteral("/cabspan/span1.cab"), bytes))
        {
            addBase(QStringLiteral("cab"), QStringLiteral("valid-span1.cab"), bytes);
            ok = writeSeedFile(rootDir, QStringLiteral("cab"), QStringLiteral("valid-span1.cab"), bytes) && ok;
        }
    }
    else
    {
        std::printf("NOTE no fixtures found relative to exe (../fixtures, "
                    "../../tests/fixtures, ../../../tests/fixtures); synthetic seeds only\n");
    }

    // Deterministic mutations of every base seed: 4 variants each.
    for (std::size_t i = 0; i < bases.size(); ++i)
    {
        const SeedBase& base = bases[i];
        QString stem = base.fileName;
        QString suffix;
        const int dot = stem.lastIndexOf(QLatin1Char('.'));
        if (dot > 0)
        {
            suffix = stem.mid(dot);
            stem = stem.left(dot);
        }
        DeterministicRng rng(0x5EED0000ull + static_cast<std::uint64_t>(i));
        for (int m = 0; m < 4; ++m)
        {
            const QString name = QStringLiteral("mut-%1-%2%3").arg(stem).arg(m).arg(suffix);
            ok = writeSeedFile(rootDir, base.subdir, name, mutate(base.bytes, m, rng)) && ok;
        }
    }

    std::printf(ok ? "GEN-SEEDS done\n" : "GEN-SEEDS finished with errors\n");
    return ok;
}

} // namespace

int main(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);
    const QStringList args = app.arguments();

    if (args.size() >= 2 && (args.at(1) == QStringLiteral("--help") || args.at(1) == QStringLiteral("-h")))
    {
        printUsage(stdout);
        return 0;
    }

    // --gen-seeds <dir>  |  --gen-seeds=<dir>
    if (args.size() >= 2 && args.at(1).startsWith(QStringLiteral("--gen-seeds")))
    {
        QString dir;
        if (args.size() == 3 && args.at(1) == QStringLiteral("--gen-seeds"))
            dir = args.at(2);
        else if (args.size() == 2 && args.at(1).startsWith(QStringLiteral("--gen-seeds=")))
            dir = args.at(1).mid(QStringLiteral("--gen-seeds=").size());
        if (dir.isEmpty())
        {
            printUsage(stderr);
            return 2;
        }
        return genSeeds(dir) ? 0 : 3;
    }

    bool one = false;
    int targetIndex = 1;
    if (args.size() >= 2 && args.at(1) == QStringLiteral("--one"))
    {
        one = true;
        targetIndex = 2;
    }

    if (args.size() < targetIndex + 2 || (one && args.size() != targetIndex + 2))
    {
        printUsage(stderr);
        return 2;
    }

    Target target;
    QString error;
    if (!parseTarget(args.at(targetIndex), target, error))
    {
        std::fprintf(stderr, "ERROR %s\n", qPrintable(error));
        printUsage(stderr);
        return 2;
    }

    int failures = 0;
    for (int i = targetIndex + 1; i < args.size(); ++i)
    {
        if (processOne(target, args.at(targetIndex), args.at(i)) == ProcessResult::ReadError)
            ++failures;
    }
    return failures == 0 ? 0 : 3;
}
