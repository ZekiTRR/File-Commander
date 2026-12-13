#pragma once

#include <QByteArray>
#include <QString>

#include <cstdint>
#include <expected>
#include <map>
#include <mutex>

namespace fc::win {

// Mini-vault for secrets (VFS credentials and similar) encrypted under a
// user master password. Nothing is ever written to disk in plaintext:
// the entries live in memory only while unlocked, and the vault file
// contains exactly one AES-256-GCM ciphertext (BCrypt) of their JSON
// serialisation.
//
// Crypto (all BCrypt, no fallback):
//   * Key: PBKDF2-HMAC-SHA256 (BCryptDeriveKeyPBKDF2 over a SHA-256 HMAC
//     provider), kPbkdf2Iterations (600'000) iterations, 32-byte random
//     salt, 32-byte derived key.
//   * Encryption: AES-256-GCM (BCryptEncrypt/BCryptDecrypt with
//     BCRYPT_CHAIN_MODE_GCM) with a fresh random 12-byte nonce per save
//     and a 16-byte authentication tag. The file header (magic, version,
//     iteration count, salt, nonce) is bound as additional authenticated
//     data, so tampering with it fails authentication too.
//   * If BCrypt cannot provide PBKDF2, the RNG, or AES-GCM (provider open,
//     GCM chaining mode, or tag-length negotiation fails), unlock()/
//     setEntry() report an explicit error. There is deliberately no
//     plaintext or weaker-cipher fallback of any kind.
//
// File layout (default path <exe>/config/vault.dat -- portable rule: all
// File Commander data lives under the executable directory):
//   "FCVAULT1" | u32le version(=1) | u32le iterations | u32le saltLen |
//   salt | u32le nonceLen | nonce | u32le tagLen | tag |
//   u32le cipherLen | ciphertext
// The ciphertext is the compact JSON object {id: secret, ...} encoded
// UTF-8. Writes go to a temporary file in the same directory and are
// moved over the vault (MOVEFILE_REPLACE_EXISTING), so a failed save
// leaves the previous vault intact and the in-memory change is rolled
// back by setEntry()/removeEntry().
//
// Behaviour notes:
//   * unlock() on a missing vault file creates a new, empty vault under
//     the given password and persists it immediately. An empty password
//     is rejected. A failed unlock (wrong password, corrupt file,
//     unavailable crypto) leaves the store locked and explains itself
//     through lastError().
//   * lock() wipes the derived key and all decrypted entries from memory
//     (SecureZeroMemory) and marks the store locked.
//   * getEntry()/setEntry()/removeEntry() while locked, an empty entry
//     id, and a missing id in getEntry()/removeEntry() are explicit
//     errors (expected), never silent no-ops. Secrets may be empty.
//   * The vault file is capped at 64 MiB on read (corrupt/huge files are
//     rejected before any key derivation beyond the header checks).
//   * Thread-safe: every public method takes the internal mutex. The
//     600k-iteration derivation inside unlock() blocks other callers for
//     its duration (~a few hundred ms), which is intended.
class MasterPasswordStore final
{
public:
    // PBKDF2-HMAC-SHA256 iteration count for newly created vaults.
    static constexpr std::uint32_t kPbkdf2Iterations = 600000;

    // Default vault: <exe dir>/config/vault.dat (Settings::dataDirectory()
    // is the executable folder; "config" matches the known_hosts.sftp
    // location used by the SFTP provider).
    MasterPasswordStore();
    // Explicit vault path (tests / callers that manage their own layout).
    // An empty path falls back to the default vault path.
    explicit MasterPasswordStore(QString vaultPath);
    ~MasterPasswordStore();

    MasterPasswordStore(const MasterPasswordStore&) = delete;
    MasterPasswordStore& operator=(const MasterPasswordStore&) = delete;

    // Derives the key from `password` and decrypts the vault (creating an
    // empty one when none exists yet). Returns false -- with lastError()
    // set and the store left locked -- on a wrong password, a corrupt or
    // unsupported vault file, or unavailable BCrypt crypto. Never falls
    // back to plaintext.
    [[nodiscard]] bool unlock(const QString& password);

    // Re-encrypts the (already unlocked) vault under a new master
    // password with a fresh salt; entries stay in memory unchanged. On
    // any failure the previous key/salt and vault file are left intact
    // and the store remains unlocked under the old password.
    // lastError() explains failures.
    [[nodiscard]] bool changePassword(const QString& newPassword);

    // Wipes key material and decrypted entries; isUnlocked() becomes false.
    void lock();

    [[nodiscard]] bool isUnlocked() const;

    // Stores `secret` under `id` and persists the re-encrypted vault.
    // On a persistence failure the in-memory change is rolled back and
    // the error is returned; the previous vault file stays intact.
    [[nodiscard]] std::expected<void, QString> setEntry(const QString& id, const QString& secret);
    // The secret stored under `id`; an error when locked or when `id` is
    // unknown.
    [[nodiscard]] std::expected<QString, QString> getEntry(const QString& id) const;
    // Removes `id` and persists; an error when locked, unknown, or when
    // persistence fails (the removal is then rolled back).
    [[nodiscard]] std::expected<void, QString> removeEntry(const QString& id);

    // Last unlock/persistence failure detail (empty after success/lock()).
    [[nodiscard]] QString lastError() const;
    [[nodiscard]] const QString& vaultPath() const noexcept { return m_vaultPath; }
    [[nodiscard]] static QString defaultVaultPath();

private:
    // Callers hold m_mutex. wipeLocked() also resets unlocked state.
    void wipeLocked();
    // Re-encrypts m_entries under the current key/salt and atomically
    // replaces the vault file. Assumes unlocked state is already set.
    [[nodiscard]] std::expected<void, QString> persistLocked();

    QString m_vaultPath;
    QByteArray m_key;  // 32-byte PBKDF2 output while unlocked; empty otherwise
    QByteArray m_salt; // per-vault salt, persisted in the header
    std::uint32_t m_iterations = kPbkdf2Iterations;
    std::map<QString, QString> m_entries;
    bool m_unlocked = false;
    mutable std::mutex m_mutex;
    mutable QString m_lastError;
};

} // namespace fc::win
