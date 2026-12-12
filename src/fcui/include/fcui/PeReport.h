#pragma once

#include "fcwin/FileSecurityInfo.h"
#include "fcwin/PeInspector.h"
#include "fcwin/SignatureVerifier.h"

#include <QList>
#include <QMap>
#include <QPair>
#include <QString>

namespace fc {

// Plain-text PE report for the internal viewer's PE page, split into titled
// sections for the PE sub-tabs.
//
// Sections, in order: "Headers" (DOS Header, File Header (COFF), Optional
// Header with decoded DLL characteristics, Data Directories), "Sections",
// "Imports" (normal, delay-load and bound imports), "Exports",
// "TLS & Relocations", "Debug", "Resources", "Version Info" and
// "Certificate & Signature" (followed by any parser notes). A non-PE result
// (isPe == false) yields a single ("Headers", "Not a PE file.") section plus
// its notes, when present.
[[nodiscard]] QList<QPair<QString, QString>> peReportSections(const win::PeFileInfo& pe);

// Aggregates peReportSections() into the single plain-text report formerly
// returned directly: section texts joined by a blank line. Output is
// unchanged from the previous single-text builder.
QString buildPeReport(const win::PeFileInfo& pe);

// Plain-text file report for the internal viewer's PE "Info" sub-tab: hashes,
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
