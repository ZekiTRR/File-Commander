#pragma once

#include <QString>

namespace fc {

// Bridge to external previewers (QuickLook, Seer, Peek, ...). The previewer
// is just a command template from settings; the file path is appended as one
// argument, so any program that accepts a path works.
class ExternalPreviewer final
{
public:
    ExternalPreviewer() = delete;

    // Launches the configured previewer for `path`. Returns false when no
    // command is configured or the process could not be started.
    static bool preview(const QString& path);

    // Best-effort autodetection of an installed previewer; empty when none.
    [[nodiscard]] static QString detectCommand();
};

} // namespace fc
