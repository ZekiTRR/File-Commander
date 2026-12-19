#pragma once

namespace fc {

// Installs the process-wide WCX (Total Commander packer plugin) hooks into
// fpfs/ArchiveProvider, so archives handled by an enabled WCX plugin are
// browsed/read/extracted through the same archive:// API as built-in
// formats. Idempotent and thread-safe: safe to call more than once; no
// plugin is loaded until an archive is inspected.
void installWcxArchiveBridge();

}  // namespace fc
