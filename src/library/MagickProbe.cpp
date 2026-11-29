#include "library/MagickProbe.h"

#include <QByteArray>
#include <QFile>
#include <QHash>
#include <QList>
#include <QProcess>

#include <QScopeGuard>

#include <csignal>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace MagickProbe {

QString coderForSuffix(const QString& suffix) {
  // Every listed raster suffix, under the coder ImageMagick reads it with.
  // "svg" and "svgz" are left out on purpose. A packed .dib starts with its
  // information header and only the DIB coder reads it; a BMP named .dib
  // still reads as BMP from its signature.
  static const QHash<QString, QString> coders = {
      {QStringLiteral("jpg"), QStringLiteral("jpeg")},  {QStringLiteral("jpeg"), QStringLiteral("jpeg")},
      {QStringLiteral("jpe"), QStringLiteral("jpeg")},  {QStringLiteral("jfif"), QStringLiteral("jpeg")},
      {QStringLiteral("png"), QStringLiteral("png")},   {QStringLiteral("webp"), QStringLiteral("webp")},
      {QStringLiteral("gif"), QStringLiteral("gif")},   {QStringLiteral("bmp"), QStringLiteral("bmp")},
      {QStringLiteral("dib"), QStringLiteral("dib")},   {QStringLiteral("avif"), QStringLiteral("avif")},
      {QStringLiteral("avifs"), QStringLiteral("avif")}, {QStringLiteral("heic"), QStringLiteral("heic")},
      {QStringLiteral("heif"), QStringLiteral("heic")}, {QStringLiteral("hif"), QStringLiteral("heic")},
      {QStringLiteral("tiff"), QStringLiteral("tiff")}, {QStringLiteral("tif"), QStringLiteral("tiff")},
      {QStringLiteral("ico"), QStringLiteral("ico")},   {QStringLiteral("jxl"), QStringLiteral("jxl")},
      {QStringLiteral("jp2"), QStringLiteral("jp2")},   {QStringLiteral("jpg2"), QStringLiteral("jp2")},
      {QStringLiteral("j2k"), QStringLiteral("j2k")},   {QStringLiteral("j2c"), QStringLiteral("j2k")},
      {QStringLiteral("jpc"), QStringLiteral("j2k")},   {QStringLiteral("qoi"), QStringLiteral("qoi")},
      {QStringLiteral("psd"), QStringLiteral("psd")},   {QStringLiteral("dds"), QStringLiteral("dds")},
      {QStringLiteral("exr"), QStringLiteral("exr")},   {QStringLiteral("tga"), QStringLiteral("tga")},
      {QStringLiteral("icb"), QStringLiteral("tga")},   {QStringLiteral("tpic"), QStringLiteral("tga")},
      {QStringLiteral("vda"), QStringLiteral("tga")},   {QStringLiteral("vst"), QStringLiteral("tga")},
  };
  return coders.value(suffix.toLower());
}

QString coderForContent(const QByteArray& head) {
  const auto starts = [&head](const char* bytes, qsizetype size) {
    return head.size() >= size && head.startsWith(QByteArrayView(bytes, size));
  };
  if (starts("\xFF\xD8\xFF", 3)) return QStringLiteral("jpeg");
  if (starts("\x89PNG\r\n\x1A\n", 8)) return QStringLiteral("png");
  if (starts("GIF87a", 6) || starts("GIF89a", 6)) return QStringLiteral("gif");
  if (starts("RIFF", 4) && head.mid(8, 4) == "WEBP") return QStringLiteral("webp");
  if (starts("II*\0", 4) || starts("MM\0*", 4) || starts("II+\0", 4) || starts("MM\0+", 4)) {
    return QStringLiteral("tiff");
  }
  if (starts("8BPS", 4)) return QStringLiteral("psd");
  if (starts("DDS ", 4)) return QStringLiteral("dds");
  if (starts("qoif", 4)) return QStringLiteral("qoi");
  if (starts("\x76\x2F\x31\x01", 4)) return QStringLiteral("exr");
  if (starts("\xFF\x0A", 2) || starts("\0\0\0\x0CJXL \r\n\x87\n", 12)) return QStringLiteral("jxl");
  if (starts("\0\0\0\x0CjP  \r\n\x87\n", 12)) return QStringLiteral("jp2");
  if (starts("\xFF\x4F\xFF\x51", 4)) return QStringLiteral("j2k");
  if (head.size() >= 12 && head.mid(4, 4) == "ftyp") {
    const QByteArray brand = head.mid(8, 4);
    if (brand == "avif" || brand == "avis") return QStringLiteral("avif");
    static const QList<QByteArray> heif = {"heic", "heix", "hevc", "hevx", "heim", "heis",
                                           "hevm", "hevs", "mif1", "msf1"};
    if (heif.contains(brand)) return QStringLiteral("heic");
    return {};
  }
  if (starts("BM", 2)) return QStringLiteral("bmp");
  if (starts("\0\0\1\0", 4)) return QStringLiteral("ico");
  return {};
}

QString coderFor(const QString& path, const QString& suffix) {
  const QString named = coderForSuffix(suffix);
  // A name with no coder is not probed, whatever the file holds.
  if (named.isEmpty()) return {};
  // Without blocking: a FIFO put at this path after the scan would otherwise
  // hold the worker until something writes to it, and quitting waits on it.
  // Only a regular file, checked on the descriptor that is read, is probed.
  const int descriptor = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
  if (descriptor < 0) return {};
  const auto closeDescriptor = qScopeGuard([descriptor] { ::close(descriptor); });
  struct stat info {};
  if (::fstat(descriptor, &info) != 0 || !S_ISREG(info.st_mode)) return {};
  char head[16];
  const ssize_t size = ::read(descriptor, head, sizeof(head));
  if (size < 0) return {};
  const QString content = coderForContent(QByteArray(head, qsizetype(size)));
  if (content.isEmpty()) return named;
  // libheif reads both families through either name, and a mif1 file can be
  // either: the name decides between them.
  const auto heif = [](const QString& coder) { return coder == u"heic" || coder == u"avif"; };
  return heif(content) && heif(named) ? named : content;
}

QString argument(const QString& coder, const QString& path) {
  return coder + QLatin1Char(':') + path;
}

void isolate(QProcess* process) {
  process->setUnixProcessParameters(QProcess::UnixProcessFlag::CreateNewSession);
}

void stop(QProcess* process) {
  if (!process || process->state() == QProcess::NotRunning) return;
  // The process leads its own group, so its id names the group too. The
  // group goes first: once the leader is reaped its id could be reused.
  if (const qint64 group = process->processId(); group > 1) ::kill(-static_cast<pid_t>(group), SIGKILL);
  process->kill();
}

} // namespace MagickProbe
