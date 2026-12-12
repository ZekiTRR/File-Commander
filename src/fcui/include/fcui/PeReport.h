#pragma once

#include "fcwin/FileSecurityInfo.h"
#include "fcwin/PeInspector.h"
#include "fcwin/SignatureVerifier.h"

#include <QMap>
#include <QString>

namespace fc {

// Plain-text PE report for the internal viewer's PE page.
//
// Sections, in order: DOS Header, File Header (COFF), Optional Header
// (with decoded DLL characteristics), Data Directories, Sections, Imports,
// Delay-Load Imports, Bound Imports, Exports, TLS, Relocations, Debug
// Directory, Resources, Version Info and Certificate, followed by any
// parser notes. A non-PE result (isPe == false) yields a single
// "Not a PE file." line plus its notes, when present.
QString buildPeReport(const win::PeFileInfo& pe);

// Plain-text file report for the internal viewer's Info page: hashes,
// security descriptor / link metadata, then Authenticode signature state.
//
// `security` may be nullptr when that information is unavailable.
// `hashes` maps an algorithm name ("MD5", "SHA1", "SHA256", "SHA512") to
// its lowercase hex digest; on failure the caller stores an error
// description as the value instead (e.g. "error: ..."), which is printed
// verbatim after the algorithm name.
QString buildInfoReport(const QString& path, const win::FileSecurityInfo* security,
                        const win::SignatureInfo& signature, const QMap<QString, QString>& hashes);

} // namespace fc
