#pragma once

#include <QByteArray>
#include <QImage>

namespace fc::win {

// Decodes an image from memory through the Windows Imaging Component.
// Fallback for formats Qt has no plugin for in this build (e.g. WebP,
// TIFF, HEIF where the OS provides a codec). Returns a null QImage when
// WIC or a suitable codec is unavailable or decoding fails.
[[nodiscard]] QImage decodeImageWithWic(const QByteArray& data);

} // namespace fc::win
