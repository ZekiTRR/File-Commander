#include "fcwin/MasterPasswordStore.h"

#include "fccore/Settings.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUuid>

#include <array>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <windows.h>
#include <bcrypt.h>

namespace fc::win {
namespace {

constexpr char vaultMagic[] = "FCVAULT1";
constexpr qsizetype magicSize = static_cast<qsizetype>(sizeof(vaultMagic) - 1);
constexpr std::uint32_t vaultVersion = 1;
constexpr qsizetype keyBytes = 32;
constexpr qsizetype saltBytes = 32;
constexpr qsizetype nonceBytes = 12;
constexpr qsizetype tagBytes = 16;
constexpr std::uint32_t maxStoredIterations = 10000000;
constexpr std::uint32_t maxSaltOrNonceBytes = 64;
constexpr qint64 maxVaultFileBytes = 64 * 1024 * 1024;

struct AlgorithmDeleter
{
    void operator()(void* handle) const noexcept
    {
        if (handle != nullptr)
        {
            BCryptCloseAlgorithmProvider(static_cast<BCRYPT_ALG_HANDLE>(handle), 0);
        }
    }
};

using AlgorithmHandle = std::unique_ptr<void, AlgorithmDeleter>;

struct KeyDeleter
{
    void operator()(void* handle) const noexcept
    {
        if (handle != nullptr)
        {
            BCryptDestroyKey(static_cast<BCRYPT_KEY_HANDLE>(handle));
        }
    }
};

using KeyHandle = std::unique_ptr<void, KeyDeleter>;

// BCrypt keeps using the caller-provided key object buffer for the whole
// lifetime of the key handle, so the buffer must travel with the handle.
struct AesKeyHandle
{
    KeyHandle handle;
    std::vector<unsigned char> object;
};

QString bcryptError(const QString& context, NTSTATUS status)
{
    return QStringLiteral("%1 failed (BCrypt status 0x%2)")
        .arg(context, QString::number(static_cast<quint32>(status), 16).rightJustified(8, QLatin1Char('0')));
}

void wipeBytes(QByteArray& bytes)
{
    if (!bytes.isEmpty())
    {
        SecureZeroMemory(bytes.data(), static_cast<std::size_t>(bytes.size()));
    }
    bytes.clear();
}

[[nodiscard]] std::expected<QByteArray, QString> randomBytes(qsizetype count)
{
    QByteArray bytes;
    bytes.resize(count);
    const NTSTATUS status = BCryptGenRandom(nullptr,
                                            reinterpret_cast<PUCHAR>(bytes.data()),
                                            static_cast<ULONG>(count),
                                            BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (status < 0)
    {
        wipeBytes(bytes);
        return std::unexpected(bcryptError(QStringLiteral("Generating random vault bytes"), status));
    }
    return bytes;
}

// PBKDF2-HMAC-SHA256 through BCrypt's keyed-hash provider (the hPrf handle
// BCryptDeriveKeyPBKDF2 expects: a hash algorithm opened with
// BCRYPT_ALG_HANDLE_HMAC_FLAG).
[[nodiscard]] std::expected<QByteArray, QString> deriveKey(const QByteArray& password, const QByteArray& salt,
                                                           std::uint32_t iterations)
{
    BCRYPT_ALG_HANDLE rawAlgorithm = nullptr;
    NTSTATUS status = BCryptOpenAlgorithmProvider(&rawAlgorithm,
                                                  BCRYPT_SHA256_ALGORITHM,
                                                  nullptr,
                                                  BCRYPT_ALG_HANDLE_HMAC_FLAG);
    if (status < 0)
    {
        return std::unexpected(bcryptError(QStringLiteral("Opening the SHA-256 provider for PBKDF2"), status));
    }
    const AlgorithmHandle algorithm(rawAlgorithm);

    QByteArray derived;
    derived.resize(keyBytes);
    status = BCryptDeriveKeyPBKDF2(algorithm.get(),
                                   reinterpret_cast<PUCHAR>(const_cast<char*>(password.constData())),
                                   static_cast<ULONG>(password.size()),
                                   reinterpret_cast<PUCHAR>(const_cast<char*>(salt.constData())),
                                   static_cast<ULONG>(salt.size()),
                                   static_cast<ULONGLONG>(iterations),
                                   reinterpret_cast<PUCHAR>(derived.data()),
                                   static_cast<ULONG>(derived.size()),
                                   0);
    if (status < 0)
    {
        wipeBytes(derived);
        return std::unexpected(bcryptError(QStringLiteral("PBKDF2-HMAC-SHA256 key derivation"), status));
    }
    return derived;
}

// Opens the AES provider configured for GCM and negotiates that this build
// can actually do AES-GCM with a 16-byte tag. Any failure is an explicit
// "AES-GCM unavailable" error -- callers never fall back to another cipher.
[[nodiscard]] std::expected<AlgorithmHandle, QString> openAesGcmAlgorithm()
{
    BCRYPT_ALG_HANDLE rawAlgorithm = nullptr;
    NTSTATUS status = BCryptOpenAlgorithmProvider(&rawAlgorithm, BCRYPT_AES_ALGORITHM, nullptr, 0);
    if (status < 0)
    {
        return std::unexpected(
            QStringLiteral("AES-GCM is unavailable on this system: %1")
                .arg(bcryptError(QStringLiteral("opening the AES provider"), status)));
    }
    AlgorithmHandle algorithm(rawAlgorithm);

    status = BCryptSetProperty(algorithm.get(),
                               BCRYPT_CHAINING_MODE,
                               reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                               static_cast<ULONG>(sizeof(BCRYPT_CHAIN_MODE_GCM)),
                               0);
    if (status < 0)
    {
        return std::unexpected(QStringLiteral("AES-GCM is unavailable on this system: %1").arg(
            bcryptError(QStringLiteral("setting the AES chaining mode to GCM"), status)));
    }

    // Note: BCryptGetProperty(BCRYPT_AUTH_TAG_LENGTH) returns
    // STATUS_INVALID_PARAMETER on some Windows builds when asked on the
    // algorithm handle before a key exists, so the 16-byte tag support is
    // negotiated at encrypt/decrypt time instead: BCryptEncrypt with a
    // 16-byte authentication tag fails explicitly where AES-GCM is
    // unsupported -- still no fallback cipher, by design.
    (void)tagBytes;
    return algorithm;
}

[[nodiscard]] std::expected<AesKeyHandle, QString> aesKeyFromKey(const AlgorithmHandle& algorithm,
                                                                   const QByteArray& key)
{
    DWORD objectLength = 0;
    DWORD propertyLength = 0;
    NTSTATUS status = BCryptGetProperty(algorithm.get(),
                                        BCRYPT_OBJECT_LENGTH,
                                        reinterpret_cast<PUCHAR>(&objectLength),
                                        sizeof(objectLength),
                                        &propertyLength,
                                        0);
    if (status < 0 || objectLength == 0)
    {
        return std::unexpected(bcryptError(QStringLiteral("Querying the AES key object length"), status));
    }
    std::vector<unsigned char> keyObject(objectLength);
    BCRYPT_KEY_HANDLE rawKey = nullptr;
    status = BCryptGenerateSymmetricKey(algorithm.get(),
                                        &rawKey,
                                        keyObject.data(),
                                        static_cast<ULONG>(keyObject.size()),
                                        reinterpret_cast<PUCHAR>(const_cast<char*>(key.constData())),
                                        static_cast<ULONG>(key.size()),
                                        0);
    if (status < 0)
    {
        return std::unexpected(bcryptError(QStringLiteral("Creating the AES-GCM key"), status));
    }
    return AesKeyHandle{KeyHandle(rawKey), std::move(keyObject)};
}

struct AesGcmResult
{
    QByteArray cipherText;
    QByteArray tag;
};

[[nodiscard]] std::expected<AesGcmResult, QString> aesGcmEncrypt(const QByteArray& key, const QByteArray& plainText,
                                                                 const QByteArray& nonce, const QByteArray& aad)
{
    const auto algorithm = openAesGcmAlgorithm();
    if (!algorithm)
    {
        return std::unexpected(algorithm.error());
    }
    const auto aesKey = aesKeyFromKey(*algorithm, key);
    if (!aesKey)
    {
        return std::unexpected(aesKey.error());
    }

    AesGcmResult result;
    result.tag.resize(tagBytes);
    // GCM is a stream mode: the ciphertext is exactly as long as the plaintext.
    result.cipherText.resize(plainText.size());

    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
    BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
    authInfo.pbNonce = reinterpret_cast<PUCHAR>(const_cast<char*>(nonce.constData()));
    authInfo.cbNonce = static_cast<ULONG>(nonce.size());
    authInfo.pbAuthData = aad.isEmpty() ? nullptr : reinterpret_cast<PUCHAR>(const_cast<char*>(aad.constData()));
    authInfo.cbAuthData = static_cast<ULONG>(aad.size());
    authInfo.pbTag = reinterpret_cast<PUCHAR>(result.tag.data());
    authInfo.cbTag = static_cast<ULONG>(result.tag.size());

    DWORD cipherLength = 0;
    const NTSTATUS status = BCryptEncrypt(aesKey->handle.get(),
                                          reinterpret_cast<PUCHAR>(const_cast<char*>(plainText.constData())),
                                          static_cast<ULONG>(plainText.size()),
                                          &authInfo,
                                          nullptr,
                                          0,
                                          reinterpret_cast<PUCHAR>(result.cipherText.data()),
                                          static_cast<ULONG>(result.cipherText.size()),
                                          &cipherLength,
                                          0);
    if (status < 0 || cipherLength != plainText.size())
    {
        wipeBytes(result.cipherText);
        wipeBytes(result.tag);
        return std::unexpected(bcryptError(QStringLiteral("AES-GCM encryption"), status));
    }
    return result;
}

[[nodiscard]] std::expected<QByteArray, QString> aesGcmDecrypt(const QByteArray& key, const QByteArray& cipherText,
                                                               const QByteArray& nonce, const QByteArray& aad,
                                                               const QByteArray& tag)
{
    const auto algorithm = openAesGcmAlgorithm();
    if (!algorithm)
    {
        return std::unexpected(algorithm.error());
    }
    const auto aesKey = aesKeyFromKey(*algorithm, key);
    if (!aesKey)
    {
        return std::unexpected(aesKey.error());
    }

    QByteArray plainText;
    plainText.resize(cipherText.size());

    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
    BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
    authInfo.pbNonce = reinterpret_cast<PUCHAR>(const_cast<char*>(nonce.constData()));
    authInfo.cbNonce = static_cast<ULONG>(nonce.size());
    authInfo.pbAuthData = aad.isEmpty() ? nullptr : reinterpret_cast<PUCHAR>(const_cast<char*>(aad.constData()));
    authInfo.cbAuthData = static_cast<ULONG>(aad.size());
    authInfo.pbTag = reinterpret_cast<PUCHAR>(const_cast<char*>(tag.constData()));
    authInfo.cbTag = static_cast<ULONG>(tag.size());

    DWORD plainLength = 0;
    const NTSTATUS status = BCryptDecrypt(aesKey->handle.get(),
                                          reinterpret_cast<PUCHAR>(const_cast<char*>(cipherText.constData())),
                                          static_cast<ULONG>(cipherText.size()),
                                          &authInfo,
                                          nullptr,
                                          0,
                                          reinterpret_cast<PUCHAR>(plainText.data()),
                                          static_cast<ULONG>(plainText.size()),
                                          &plainLength,
                                          0);
    if (status < 0 || plainLength != cipherText.size())
    {
        wipeBytes(plainText);
        return std::unexpected(
            QStringLiteral("AES-GCM decryption failed (wrong master password or corrupted vault): %1")
                .arg(bcryptError(QStringLiteral("decrypting the vault"), status)));
    }
    return plainText;
}

void appendU32Le(QByteArray& out, std::uint32_t value)
{
    out.append(static_cast<char>(value & 0xFF));
    out.append(static_cast<char>((value >> 8) & 0xFF));
    out.append(static_cast<char>((value >> 16) & 0xFF));
    out.append(static_cast<char>((value >> 24) & 0xFF));
}

// Cursor over the vault file bytes; every read is bounds-checked.
struct VaultReader
{
    const QByteArray& data;
    qsizetype pos = 0;

    [[nodiscard]] bool readU32(std::uint32_t& value)
    {
        if (pos + 4 > data.size())
        {
            return false;
        }
        const auto byteAt = [this](qsizetype index) {
            return static_cast<std::uint32_t>(static_cast<unsigned char>(data.at(index)));
        };
        value = byteAt(pos) | (byteAt(pos + 1) << 8) | (byteAt(pos + 2) << 16) | (byteAt(pos + 3) << 24);
        pos += 4;
        return true;
    }

    [[nodiscard]] bool readBytes(QByteArray& out, qsizetype count)
    {
        if (count < 0 || pos + count > data.size())
        {
            return false;
        }
        out = data.mid(pos, count);
        pos += count;
        return true;
    }
};

[[nodiscard]] QByteArray headerPrefix(std::uint32_t iterations, const QByteArray& salt, const QByteArray& nonce)
{
    QByteArray prefix(vaultMagic, magicSize);
    appendU32Le(prefix, vaultVersion);
    appendU32Le(prefix, iterations);
    appendU32Le(prefix, static_cast<std::uint32_t>(salt.size()));
    prefix.append(salt);
    appendU32Le(prefix, static_cast<std::uint32_t>(nonce.size()));
    prefix.append(nonce);
    return prefix;
}

} // namespace

MasterPasswordStore::MasterPasswordStore()
    : MasterPasswordStore(defaultVaultPath())
{
}

MasterPasswordStore::MasterPasswordStore(QString vaultPath)
    : m_vaultPath(vaultPath.isEmpty() ? defaultVaultPath() : std::move(vaultPath))
{
}

MasterPasswordStore::~MasterPasswordStore()
{
    const std::lock_guard lock(m_mutex);
    wipeLocked();
}

QString MasterPasswordStore::defaultVaultPath()
{
    return QDir(Settings::dataDirectory()).filePath(QStringLiteral("config/vault.dat"));
}

void MasterPasswordStore::wipeLocked()
{
    wipeBytes(m_key);
    wipeBytes(m_salt);
    m_entries.clear();
    m_unlocked = false;
}

bool MasterPasswordStore::changePassword(const QString& newPassword)
{
    const std::lock_guard lock(m_mutex);
    if (!m_unlocked)
    {
        m_lastError = QStringLiteral("Master password store is locked");
        return false;
    }
    if (newPassword.isEmpty())
    {
        m_lastError = QStringLiteral("Master password must not be empty");
        return false;
    }
    const auto salt = randomBytes(saltBytes);
    if (!salt)
    {
        m_lastError = salt.error();
        return false;
    }
    auto newKey = deriveKey(newPassword.toUtf8(), *salt, m_iterations);
    if (!newKey)
    {
        m_lastError = newKey.error();
        return false;
    }
    QByteArray oldKey = m_key;
    QByteArray oldSalt = m_salt;
    m_key = *newKey;
    wipeBytes(*newKey);
    m_salt = *salt;
    if (const auto persisted = persistLocked(); !persisted)
    {
        // Roll back to the old key/salt; the previous vault file is
        // untouched because persistLocked replaces it atomically.
        wipeBytes(m_key);
        m_key = oldKey;
        m_salt = oldSalt;
        m_lastError = persisted.error();
        return false;
    }
    wipeBytes(oldKey);
    m_lastError.clear();
    return true;
}

void MasterPasswordStore::lock()
{
    const std::lock_guard lock(m_mutex);
    wipeLocked();
    m_lastError.clear();
}

bool MasterPasswordStore::isUnlocked() const
{
    const std::lock_guard lock(m_mutex);
    return m_unlocked;
}

QString MasterPasswordStore::lastError() const
{
    const std::lock_guard lock(m_mutex);
    return m_lastError;
}

bool MasterPasswordStore::unlock(const QString& password)
{
    const std::lock_guard lock(m_mutex);
    wipeLocked();
    m_lastError.clear();
    m_iterations = kPbkdf2Iterations;

    if (password.isEmpty())
    {
        m_lastError = QStringLiteral("Master password must not be empty");
        return false;
    }
    const QByteArray passwordBytes = password.toUtf8();

    const QFileInfo vaultInfo(m_vaultPath);
    if (!vaultInfo.exists())
    {
        // First unlock ever: a new empty vault under this password.
        const auto salt = randomBytes(saltBytes);
        if (!salt)
        {
            m_lastError = salt.error();
            return false;
        }
        const auto key = deriveKey(passwordBytes, *salt, m_iterations);
        if (!key)
        {
            m_lastError = key.error();
            return false;
        }
        m_key = *key;
        m_salt = *salt;
        m_unlocked = true;
        const auto persisted = persistLocked();
        if (!persisted)
        {
            m_lastError = persisted.error();
            wipeLocked();
            return false;
        }
        m_lastError.clear();
        return true;
    }

    QFile vaultFile(m_vaultPath);
    if (vaultInfo.size() > maxVaultFileBytes || !vaultFile.open(QIODevice::ReadOnly))
    {
        m_lastError = QStringLiteral("Cannot read vault file %1: %2")
                          .arg(QDir::toNativeSeparators(m_vaultPath), vaultFile.errorString());
        return false;
    }
    const QByteArray vaultBytes = vaultFile.readAll();

    VaultReader reader{vaultBytes, 0};
    QByteArray magic;
    std::uint32_t version = 0;
    std::uint32_t iterations = 0;
    std::uint32_t saltSize = 0;
    std::uint32_t nonceSize = 0;
    std::uint32_t tagSize = 0;
    std::uint32_t cipherSize = 0;
    QByteArray salt;
    QByteArray nonce;
    QByteArray tag;
    QByteArray cipherText;
    const bool headerOk = reader.readBytes(magic, magicSize) && magic == QByteArray(vaultMagic, magicSize)
                          && reader.readU32(version) && version == vaultVersion && reader.readU32(iterations)
                          && iterations >= 1 && iterations <= maxStoredIterations && reader.readU32(saltSize)
                          && saltSize >= 1 && saltSize <= maxSaltOrNonceBytes
                          && reader.readBytes(salt, static_cast<qsizetype>(saltSize)) && reader.readU32(nonceSize)
                          && nonceSize >= 1 && nonceSize <= maxSaltOrNonceBytes
                          && reader.readBytes(nonce, static_cast<qsizetype>(nonceSize));
    if (!headerOk)
    {
        m_lastError = QStringLiteral("Vault file %1 is corrupted or has an unsupported format (bad header)")
                          .arg(QDir::toNativeSeparators(m_vaultPath));
        return false;
    }
    // Everything up to here is the AAD: the header is authenticated, so a
    // tampered iteration count or salt fails decryption, not just parsing.
    const QByteArray aad = vaultBytes.left(reader.pos);

    const bool bodyOk = reader.readU32(tagSize) && tagSize == static_cast<std::uint32_t>(tagBytes)
                        && reader.readBytes(tag, static_cast<qsizetype>(tagSize)) && reader.readU32(cipherSize)
                        && reader.readBytes(cipherText, static_cast<qsizetype>(cipherSize))
                        && reader.pos == vaultBytes.size();
    if (!bodyOk)
    {
        m_lastError = QStringLiteral("Vault file %1 is corrupted or has an unsupported format (bad body)")
                          .arg(QDir::toNativeSeparators(m_vaultPath));
        return false;
    }

    auto key = deriveKey(passwordBytes, salt, iterations);
    if (!key)
    {
        m_lastError = key.error();
        return false;
    }
    const auto plainText = aesGcmDecrypt(*key, cipherText, nonce, aad, tag);
    if (!plainText)
    {
        wipeBytes(*key);
        m_lastError = plainText.error();
        return false;
    }

    const QJsonDocument document = QJsonDocument::fromJson(*plainText);
    if (document.isNull() || !document.isObject())
    {
        wipeBytes(const_cast<QByteArray&>(*plainText));
        wipeBytes(*key);
        m_lastError = QStringLiteral("Vault contents are corrupted (not a JSON object)");
        return false;
    }
    std::map<QString, QString> entries;
    const QJsonObject object = document.object();
    for (auto it = object.begin(); it != object.end(); ++it)
    {
        if (!it.value().isString())
        {
            wipeBytes(const_cast<QByteArray&>(*plainText));
            wipeBytes(*key);
            m_lastError = QStringLiteral("Vault contents are corrupted (non-string secret for id '%1')").arg(it.key());
            return false;
        }
        entries[it.key()] = it.value().toString();
    }
    wipeBytes(const_cast<QByteArray&>(*plainText));

    m_key = *key;
    wipeBytes(*key);
    m_salt = salt;
    m_iterations = iterations;
    m_entries = std::move(entries);
    m_unlocked = true;
    m_lastError.clear();
    return true;
}

std::expected<void, QString> MasterPasswordStore::persistLocked()
{
    QJsonObject object;
    for (const auto& [id, secret] : m_entries)
    {
        object.insert(id, secret);
    }
    const QByteArray plainText = QJsonDocument(object).toJson(QJsonDocument::Compact);

    const auto nonce = randomBytes(nonceBytes);
    if (!nonce)
    {
        return std::unexpected(nonce.error());
    }
    const QByteArray prefix = headerPrefix(m_iterations, m_salt, *nonce);
    const auto encrypted = aesGcmEncrypt(m_key, plainText, *nonce, prefix);
    if (!encrypted)
    {
        return std::unexpected(encrypted.error());
    }

    QByteArray fileBytes = prefix;
    appendU32Le(fileBytes, static_cast<std::uint32_t>(encrypted->tag.size()));
    fileBytes.append(encrypted->tag);
    appendU32Le(fileBytes, static_cast<std::uint32_t>(encrypted->cipherText.size()));
    fileBytes.append(encrypted->cipherText);

    const QString directory = QFileInfo(m_vaultPath).absolutePath();
    if (!QDir().mkpath(directory))
    {
        return std::unexpected(
            QStringLiteral("Cannot create vault directory: %1").arg(QDir::toNativeSeparators(directory)));
    }

    // Write-temp-then-move in the same directory: the vault is replaced
    // atomically and a failed write leaves the previous vault intact.
    const QString tempPath =
        m_vaultPath + QStringLiteral(".tmp-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
    {
        QFile tempFile(tempPath);
        if (!tempFile.open(QIODevice::WriteOnly | QIODevice::Truncate) || tempFile.write(fileBytes) != fileBytes.size())
        {
            const QString error = tempFile.errorString();
            tempFile.close();
            QFile::remove(tempPath);
            return std::unexpected(
                QStringLiteral("Cannot write vault file %1: %2").arg(QDir::toNativeSeparators(m_vaultPath), error));
        }
        tempFile.close();
    }
    const std::wstring tempWide = QDir::toNativeSeparators(tempPath).toStdWString();
    const std::wstring destWide = QDir::toNativeSeparators(m_vaultPath).toStdWString();
    if (MoveFileExW(tempWide.c_str(), destWide.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == FALSE)
    {
        const DWORD error = GetLastError();
        QFile::remove(tempPath);
        return std::unexpected(QStringLiteral("Cannot replace vault file %1 (Windows error %2)")
                                   .arg(QDir::toNativeSeparators(m_vaultPath))
                                   .arg(error));
    }
    return {};
}

std::expected<void, QString> MasterPasswordStore::setEntry(const QString& id, const QString& secret)
{
    const std::lock_guard lock(m_mutex);
    if (id.isEmpty())
    {
        return std::unexpected(QStringLiteral("Vault entry id must not be empty"));
    }
    if (!m_unlocked)
    {
        return std::unexpected(QStringLiteral("MasterPasswordStore is locked"));
    }
    const auto previous = m_entries.find(id);
    const std::optional<QString> previousSecret =
        previous == m_entries.end() ? std::nullopt : std::optional<QString>(previous->second);
    m_entries[id] = secret;
    const auto persisted = persistLocked();
    if (!persisted)
    {
        if (previousSecret)
        {
            m_entries[id] = *previousSecret;
        }
        else
        {
            m_entries.erase(id);
        }
        m_lastError = persisted.error();
        return persisted;
    }
    m_lastError.clear();
    return {};
}

std::expected<QString, QString> MasterPasswordStore::getEntry(const QString& id) const
{
    const std::lock_guard lock(m_mutex);
    if (!m_unlocked)
    {
        return std::unexpected(QStringLiteral("MasterPasswordStore is locked"));
    }
    const auto it = m_entries.find(id);
    if (it == m_entries.end())
    {
        return std::unexpected(QStringLiteral("No vault entry with id '%1'").arg(id));
    }
    return it->second;
}

std::expected<void, QString> MasterPasswordStore::removeEntry(const QString& id)
{
    const std::lock_guard lock(m_mutex);
    if (!m_unlocked)
    {
        return std::unexpected(QStringLiteral("MasterPasswordStore is locked"));
    }
    const auto it = m_entries.find(id);
    if (it == m_entries.end())
    {
        return std::unexpected(QStringLiteral("No vault entry with id '%1'").arg(id));
    }
    const QString removedSecret = it->second;
    m_entries.erase(it);
    const auto persisted = persistLocked();
    if (!persisted)
    {
        m_entries[id] = removedSecret;
        m_lastError = persisted.error();
        return persisted;
    }
    m_lastError.clear();
    return {};
}

} // namespace fc::win
