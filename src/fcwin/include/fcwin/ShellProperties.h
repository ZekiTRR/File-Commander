#pragma once

#include <QMap>
#include <QString>

namespace fc::win {

// Reads a curated set of Windows shell properties (EXIF / media / audio
// tags) for `path` through IShellItem2/IPropertyStore. Synchronous and safe
// to call from any thread: COM is initialized (MTA) per call when needed.
//
// Keys are canonical lowercase dotted names and are only present when the
// underlying property exists and is non-empty:
//   exif.datetime  shell.datetaken   (System.Photo.DateTaken, fallback
//                                     System.Media.DateEncoded; local ISO
//                                     "yyyy-MM-ddTHH:mm:ss")
//   exif.make                          (camera manufacturer)
//   exif.model                         (camera model)
//   exif.width   shell.width           (System.Image.HorizontalSize)
//   exif.height  shell.height          (System.Image.VerticalSize)
//   media.duration                     (System.Media.Duration, whole seconds)
//   media.width                        (System.Video.FrameWidth, fallback
//                                       System.Image.HorizontalSize)
//   media.height                       (System.Video.FrameHeight, fallback
//                                       System.Image.VerticalSize)
//   audio.title                        (System.Title)
//   audio.artist                       (System.Music.Artist, "; "-joined)
//   audio.album                        (System.Music.AlbumTitle)
//   audio.year                         (System.Media.Year)
//   audio.track                        (System.Music.TrackNumber)
//   audio.duration                     (same seconds as media.duration)
//
// Returns an empty map when the path cannot be bound or has no properties.
[[nodiscard]] QMap<QString, QString> shellFileProperties(const QString& path);

} // namespace fc::win
