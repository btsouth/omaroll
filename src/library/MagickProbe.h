#pragma once

#include <QString>

class QProcess;

// How Omaroll hands a picture to `magick identify`.
//
// Given a bare path, ImageMagick picks its coder from the file's first bytes,
// whatever the name says. A PostScript or PDF file named holiday.jpg is then
// run through Ghostscript, and an SVG or MVG one through those renderers.
// A coder prefix ("jpeg:/path") switches that guessing off, so every probe
// names one of the coders below and nothing else is ever chosen.
namespace MagickProbe {

// The coder to read |path| with, or empty when the file is not probed. It is
// the listed raster format the file's first bytes show (a PNG saved as .jpg
// reads as PNG), or else the one its |suffix| names. Reads a few bytes of the
// file, so it belongs on a worker.
[[nodiscard]] QString coderFor(const QString& path, const QString& suffix);

// The coder for a listed suffix alone, or empty. Vector formats have none:
// they carry no EXIF and their coders render through delegates.
[[nodiscard]] QString coderForSuffix(const QString& suffix);

// The coder the first bytes of a file show, or empty when they are not one
// of the listed raster formats.
[[nodiscard]] QString coderForContent(const QByteArray& head);

// "coder:path", the only form a path is passed to ImageMagick in.
[[nodiscard]] QString argument(const QString& coder, const QString& path);

// Starts |process| as the leader of its own session, so stop() reaches the
// helpers it started (a delegate such as gs) and not only the tool itself.
// Call before start(). Qt still uses vfork for this.
void isolate(QProcess* process);

// Kills the process and everything in its group. Safe on a process that was
// never started or has already gone.
void stop(QProcess* process);

} // namespace MagickProbe
