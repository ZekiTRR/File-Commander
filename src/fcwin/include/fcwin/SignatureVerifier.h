#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QString>

namespace fc::win {

enum class SignatureStatus
{
    Valid,
    InvalidSignature,
    UntrustedRoot,
    Expired,
    Revoked,
    NoSignature,
    UnknownError
};

struct SignatureInfo
{
    SignatureStatus status = SignatureStatus::UnknownError;
    // Diagnostic text only (callers translate by `status`); not localized.
    QString statusText;
    bool hasSignature = false;
    QString signerSubject;
    QString signerIssuer;
    QDateTime notBefore;
    QDateTime notAfter;
    QByteArray thumbprintSha1;
};

// Verifies the Authenticode/signature trust of `path` via WinVerifyTrust
// (WINTRUST_ACTION_GENERIC_VERIFY_V2). Signer details are filled in only for
// PE files whose security directory holds a PKCS#7 signed-data certificate;
// they stay empty when extraction is not applicable or fails. Blocking;
// callers on the UI thread must run it on a worker pool.
[[nodiscard]] SignatureInfo verifyFileSignature(const QString& path);

} // namespace fc::win
