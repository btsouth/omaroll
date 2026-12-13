#include "actions/ActionLauncher.h"
#include "actions/ActionRegistry.h"
#include "actions/ClipboardServe.h"
#include "actions/TailscalePeers.h"
#include "actions/TrashRestore.h"
#include "app/AppSettings.h"
#include "app/VideoPresentation.h"
#include <QVideoFrameFormat>
#include "app/DemoLibrary.h"
#include "app/Diagnostics.h"
#include "app/HyprlandSetup.h"
#include "app/HeadlessAudio.h"
#include "app/VideoPlayback.h"
#include "app/VideoWarmup.h"
#include "app/SingleInstance.h"
#include "app/OpenRequest.h"
#include "app/LaunchRequest.h"
#include "app/MimeDefaults.h"
#include <QLocalServer>
#include <QLocalSocket>
#include <QMimeDatabase>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include "library/TagNames.h"
#include "library/CaptureFilterModel.h"
#include "library/FolderTreeModel.h"
#include <QAbstractItemModelTester>
#include "library/CaptureModel.h"
#include "library/CaptureRoles.h"
#include "library/DuplicateIndex.h"
#include "library/EmbeddedMetadata.h"
#include <QtEndian>
#include "library/MediaMetadataIndex.h"
#include "library/MagickProbe.h"
#include "library/MediaInspector.h"
#include "library/SimilarityIndex.h"
#include "library/SectionRows.h"
#include "edit/ImageEditor.h"
#include "edit/ClipboardImage.h"
#include "edit/ClipboardText.h"
#include "actions/FileDrag.h"
#include "edit/CopyOutput.h"
#include "edit/JpegExif.h"
#include "edit/JpegTransform.h"
#include "matte/HueExtractor.h"
#include "matte/MatteComposer.h"
#include "pdf/PdfApp.h"
#include "pdf/PdfInspector.h"
#include "pdf/PdfSupport.h"
#include "search/OcrIndex.h"
#include "search/QrDetector.h"
#include "subtitles/SubtitleIndex.h"
#include "sources/CameraRaw.h"
#include "sources/CaptureLocations.h"
#include "sources/CaptureScanner.h"
#include "sources/FileVersion.h"
#include "theme/CheckerProvider.h"
#include "theme/OmarchyTheme.h"
#include "thumbs/ThumbnailCache.h"
#include "viewer/HyprlandPlacement.h"
#include "viewer/ViewerSession.h"
#include "viewer/ViewerSort.h"

#include <QClipboard>
#include <QColorSpace>
#include <QBuffer>
#include <QCryptographicHash>
#include <QDataStream>
#include <QImageIOHandler>
#include <QElapsedTimer>
#include <QImageReader>
#include <QImageWriter>
#include <QPainter>
#include <QPdfWriter>
#include <QProcess>
#include <QScopeGuard>
#include <QRandomGenerator>
#include <ctime>
#include <QSaveFile>
#include <QSignalSpy>
#include <QSemaphore>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTransform>
#include <QTimer>
#include <QThreadPool>
#include <QFileInfo>
#include <QLibraryInfo>
#include <QtTest>

#include <fcntl.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <functional>
#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <future>
#include <memory>
#include <cstring>
#include <dlfcn.h>
#include <thread>

using namespace Qt::StringLiterals;

namespace {

std::future<SingleInstance::Result> notifyInstance(const QString& server, const QStringList& paths = {},
                                                bool library = false) {
  return std::async(std::launch::async, [server, paths, library] {
    SingleInstance sender(server);
    return sender.claimOrNotify(paths, library);
  });
}

// A JPEG carrying a single EXIF Orientation tag. Qt cannot write one, and the
// alternatives (ImageMagick, exiftool) are not guaranteed on a build machine,
// so the APP1 segment is assembled by hand and inserted after the SOI marker.
QByteArray withExifOrientation(const QByteArray& jpeg, quint16 orientation) {
  if (jpeg.size() < 2 || static_cast<quint8>(jpeg.at(0)) != 0xFF ||
      static_cast<quint8>(jpeg.at(1)) != 0xD8) {
    return jpeg;
  }
  QByteArray payload;
  payload.append("Exif\0\0", 6);
  QByteArray tiff;
  const quint16 length = static_cast<quint16>(2 + 6 + 8 + 18);
  QByteArray app1;
  app1.append(static_cast<char>(0xFF));
  app1.append(static_cast<char>(0xE1));
  app1.append(static_cast<char>((length >> 8) & 0xFF));
  app1.append(static_cast<char>(length & 0xFF));
  tiff.append("MM", 2);                        // big-endian
  tiff.append("\x00\x2A", 2);                  // 42
  tiff.append("\x00\x00\x00\x08", 4);          // IFD0 at offset 8
  tiff.append("\x00\x01", 2);                  // one entry
  tiff.append("\x01\x12", 2);                  // Orientation
  tiff.append("\x00\x03", 2);                  // SHORT
  tiff.append("\x00\x00\x00\x01", 4);          // count 1
  tiff.append(static_cast<char>((orientation >> 8) & 0xFF));
  tiff.append(static_cast<char>(orientation & 0xFF));
  tiff.append("\x00\x00", 2);                  // value padded to 4 bytes
  tiff.append("\x00\x00\x00\x00", 4);          // no next IFD
  app1.append(payload);
  app1.append(tiff);
  return jpeg.left(2) + app1 + jpeg.mid(2);
}


// Offsets inside cameraExif()'s TIFF block, from the start of "Exif\0\0".
constexpr int kExifOrientation = 6 + 30;
constexpr int kExifNextIfd = 6 + 46;
constexpr int kExifMake = 6 + 50;
constexpr int kExifPixelX = 6 + 84;
constexpr int kExifPixelY = 6 + 96;
constexpr int kExifDate = 6 + 104;

// A JPEG with EXIF as a phone writes it: camera, orientation, the date taken
// and pixel size in the EXIF IFD, and an embedded preview's IFD1. Laid out
// by hand, little endian, at the offsets above.
QByteArray withCameraExif(const QByteArray& jpeg, quint16 orientation, const QSize& pixels) {
  QByteArray t;
  const auto u16 = [&t](quint32 v) { t.append(char(v & 0xFF)); t.append(char((v >> 8) & 0xFF)); };
  const auto u32 = [&u16](quint32 v) { u16(v & 0xFFFF); u16(v >> 16); };
  t.append("II", 2); u16(42); u32(8);
  u16(3);                                                   // IFD0 at 8
  u16(0x010F); u16(2); u32(11); u32(50);                    // Make
  u16(0x0112); u16(3); u32(1); u16(orientation); u16(0);    // Orientation
  u16(0x8769); u16(4); u32(1); u32(62);                     // EXIF IFD
  u32(124);                                                 // IFD1
  t.append("OmarollCam\0\0", 12);                           // at 50
  u16(3);                                                   // EXIF IFD at 62
  u16(0x9003); u16(2); u32(20); u32(104);                   // DateTimeOriginal
  u16(0xA002); u16(4); u32(1); u32(quint32(pixels.width()));
  u16(0xA003); u16(4); u32(1); u32(quint32(pixels.height()));
  u32(0);
  t.append("2026:11:08 12:34:56\0", 20);                    // at 104
  u16(1); u16(0x0103); u16(3); u32(1); u16(6); u16(0); u32(0); // IFD1 at 124
  const QByteArray payload = QByteArray("Exif\0\0", 6) + t;
  const quint16 length = quint16(payload.size() + 2);
  QByteArray app1;
  app1.append(char(0xFF)); app1.append(char(0xE1));
  app1.append(char(length >> 8)); app1.append(char(length & 0xFF));
  return jpeg.left(2) + app1 + payload + jpeg.mid(2);
}

quint32 exifLittle(const QByteArray& jpeg, int offset, int bytes) {
  const qsizetype base = jpeg.indexOf(QByteArray("Exif\0\0", 6));
  if (base < 0 || base + offset + bytes > jpeg.size()) return 0xFFFFFFFF;
  quint32 value = 0;
  for (int i = bytes - 1; i >= 0; --i) value = (value << 8) | quint8(jpeg.at(base + offset + i));
  return value;
}

QByteArray readBytes(const QString& path) {
  QFile file(path);
  return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// A grey picture no turn or flip maps onto itself: a gradient on the left,
// bands on the right.
QImage asymmetricGrey(const QSize& size) {
  QImage image(size, QImage::Format_Grayscale8);
  for (int y = 0; y < size.height(); ++y)
    for (int x = 0; x < size.width(); ++x)
      image.setPixel(x, y, x < size.width() / 2 ? (x * 4 + y) % 256 : 255 - (y * 5) % 256);
  return image;
}

QImage readUpright(const QString& path) {
  QImageReader reader(path);
  reader.setAutoTransform(true);
  return reader.read().convertToFormat(QImage::Format_Grayscale8);
}

int greyDifference(const QImage& a, const QImage& b) {
  if (a.size() != b.size()) return 999;
  const QImage left = a.convertToFormat(QImage::Format_Grayscale8);
  const QImage right = b.convertToFormat(QImage::Format_Grayscale8);
  int worst = 0;
  for (int y = 0; y < left.height(); ++y)
    for (int x = 0; x < left.width(); ++x)
      worst = std::max(worst, qAbs(qGray(left.pixel(x, y)) - qGray(right.pixel(x, y))));
  return worst;
}

struct ViewCopy {
  QString output;
  QString note;
  QString error;
};

ViewCopy saveViewCopyAndWait(const QString& path, int turns, bool flipH, bool flipV,
                             const QString& entry = {}) {
  ImageEditor editor;
  QSignalSpy saved(&editor, &ImageEditor::viewCopySaved);
  QSignalSpy failed(&editor, &ImageEditor::failed);
  editor.saveViewCopy(path, turns, flipH, flipV, 7, entry);
  if (!QTest::qWaitFor([&] { return saved.size() + failed.size() > 0; }, 20000)) return {{}, {}, "timeout"};
  if (!failed.isEmpty()) return {{}, {}, failed.first().first().toString()};
  return {saved.first().at(0).toString(), saved.first().at(1).toString(), {}};
}

// A stand-in for jpegtran on PATH, for the time it is in scope.
struct FakeJpegtran {
  QTemporaryDir dir;
  QByteArray previousPath = qgetenv("PATH");
  explicit FakeJpegtran(const QByteArray& body) {
    QFile helper(dir.filePath(QStringLiteral("jpegtran")));
    if (helper.open(QIODevice::WriteOnly)) {
      helper.write("#!/bin/sh\n" + body);
      helper.close();
      helper.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    }
    qputenv("PATH", dir.path().toUtf8() + ':' + previousPath);
  }
  ~FakeJpegtran() { qputenv("PATH", previousPath); }
};

quint32 pngCrc(const QByteArray& data) {
  quint32 crc = 0xFFFFFFFF;
  for (const char byte : data) {
    crc ^= quint8(byte);
    for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320 & (0 - (crc & 1)));
  }
  return ~crc;
}

// One TIFF entry for cameraTiff(): ASCII text, or unsigned integers, or a
// single rational as numerator and denominator.
struct TiffField {
  quint16 tag = 0;
  quint16 type = 0;
  QList<quint32> values;
  QByteArray text;
};

// A TIFF structure the way cameras write one: IFD0, and when |exif| is given,
// an Exif IFD it points to. Values longer than four bytes follow the IFDs.
QByteArray cameraTiff(bool bigEndian, const QList<TiffField>& first,
                      const QList<TiffField>& exif = {}) {
  const auto put16 = [bigEndian](QByteArray& out, quint32 value) {
    const char bytes[] = {char(value >> (bigEndian ? 8 : 0)), char(value >> (bigEndian ? 0 : 8))};
    out.append(bytes, 2);
  };
  const auto put32 = [bigEndian](QByteArray& out, quint32 value) {
    for (int index = 0; index < 4; ++index) {
      out.append(char(value >> (bigEndian ? 24 - 8 * index : 8 * index)));
    }
  };
  QList<TiffField> zeroth = first;
  const quint32 firstAt = 8;
  const quint32 exifAt = firstAt + 2 + 12 * quint32(zeroth.size() + (exif.isEmpty() ? 0 : 1)) + 4;
  if (!exif.isEmpty()) {
    zeroth.append({0x8769, 4, {exifAt}, {}});
  }
  quint32 dataAt = exifAt + (exif.isEmpty() ? 0 : 2 + 12 * quint32(exif.size()) + 4);

  QByteArray out(bigEndian ? "MM" : "II", 2);
  put16(out, 42);
  put32(out, firstAt);
  QByteArray data;
  const auto directory = [&](const QList<TiffField>& fields) {
    put16(out, quint32(fields.size()));
    for (const TiffField& field : fields) {
      put16(out, field.tag);
      put16(out, field.type);
      if (field.type == 2) {
        const QByteArray text = field.text + '\0';
        put32(out, quint32(text.size()));
        if (text.size() <= 4) {
          out.append(text.leftJustified(4, '\0'));
        } else {
          put32(out, dataAt + quint32(data.size()));
          data.append(text);
        }
      } else if (field.type == 5) {
        put32(out, 1);
        put32(out, dataAt + quint32(data.size()));
        put32(data, field.values.value(0));
        put32(data, field.values.value(1));
      } else {
        put32(out, quint32(field.values.size()));
        if (field.type == 3) {
          put16(out, field.values.value(0));
          put16(out, 0);
        } else {
          put32(out, field.values.value(0));
        }
      }
    }
    put32(out, 0);
  };
  directory(zeroth);
  if (!exif.isEmpty()) {
    directory(exif);
  }
  return out + data;
}

QList<TiffField> rawCameraFields(quint16 orientation) {
  return {{0x010F, 2, {}, "SONY"}, {0x0110, 2, {}, "ILCE-7CM2"}, {0x0112, 3, {orientation}, {}}};
}

QList<TiffField> rawShotFields() {
  return {{0x829A, 5, {1, 160}, {}},
          {0x829D, 5, {32, 10}, {}},
          {0x8827, 3, {3200}, {}},
          {0x9003, 2, {}, "2026:10:01 08:32:17"},
          {0x920A, 5, {280, 10}, {}},
          {0xA434, 2, {}, "E 28-200mm F2.8-5.6 A071"}};
}

// An ISO base media box.
QByteArray box(const QByteArray& type, const QByteArray& payload) {
  const quint32 size = quint32(8 + payload.size());
  QByteArray out;
  for (int index = 0; index < 4; ++index) {
    out.append(char(size >> (24 - 8 * index)));
  }
  return out + type + payload;
}

QString rawFixture(const QString& name) {
  return QFINDTESTDATA(QStringLiteral("fixtures/raw/") + name);
}

QByteArray fileHash(const QString& path) {
  QFile file(path);
  return file.open(QIODevice::ReadOnly)
             ? QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256)
             : QByteArray();
}

// Generated pictures for the similar-picture corpus. Glyph blocks stand in for
// text, so the corpus does not depend on installed fonts.
void drawGlyphLine(QPainter& painter, QRandomGenerator& random, int x, int y, int glyph,
                   int characters, const QColor& ink) {
  for (int index = 0; index < characters; ++index) {
    const int left = x + index * glyph;
    if (random.bounded(6) == 0) continue; // a space
    const int width = glyph - 2;
    const int height = glyph * 3 / 2;
    painter.fillRect(left, y, std::max(1, width / 4), height, ink);
    painter.fillRect(left, y + random.bounded(std::max(1, height - 2)), width,
                     std::max(1, glyph / 5), ink);
    if (random.bounded(2)) painter.fillRect(left + width - 2, y + height / 3, 2, height / 2, ink);
  }
}

QImage terminalShot(quint32 seed) {
  QImage image(1280, 720, QImage::Format_RGB32);
  image.fill(QColor(30, 30, 46));
  QPainter painter(&image);
  QRandomGenerator random(seed);
  const int lines = 16 + random.bounded(10);
  for (int line = 0; line < lines; ++line) {
    drawGlyphLine(painter, random, 14, 14 + line * 22, 9, 6 + random.bounded(70),
                  QColor(200, 202, 230));
  }
  return image;
}

QImage documentShot(quint32 seed) {
  QImage image(1000, 640, QImage::Format_RGB32);
  image.fill(Qt::white);
  QPainter painter(&image);
  QRandomGenerator random(seed);
  const int lines = 3 + random.bounded(2);
  for (int line = 0; line < lines; ++line) {
    drawGlyphLine(painter, random, 20, 30 + line * 44, 15, 10 + random.bounded(16),
                  QColor(40, 40, 40));
  }
  return image;
}

QImage photoScene(quint32 seed) {
  QImage image(960, 640, QImage::Format_RGB32);
  QPainter painter(&image);
  painter.setRenderHint(QPainter::Antialiasing);
  QRandomGenerator random(seed);
  QLinearGradient gradient(0, 0, image.width(), image.height() * (seed % 2 ? -1 : 1));
  gradient.setColorAt(0, QColor::fromHsv(int(random.bounded(360)), 160, 140));
  gradient.setColorAt(1, QColor::fromHsv(int(random.bounded(360)), 120, 230));
  painter.fillRect(image.rect(), gradient);
  for (int index = 0; index < 14; ++index) {
    const int radius = 30 + random.bounded(90);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor::fromHsv(int(random.bounded(360)), 150 + random.bounded(100),
                                     120 + random.bounded(130), 210));
    painter.drawEllipse(QPoint(random.bounded(image.width()), random.bounded(image.height())),
                        radius, radius);
  }
  return image;
}

QImage brightened(const QImage& source) {
  QImage image = source.convertToFormat(QImage::Format_RGB32);
  for (int y = 0; y < image.height(); ++y) {
    auto* line = reinterpret_cast<QRgb*>(image.scanLine(y));
    for (int x = 0; x < image.width(); ++x) {
      const auto lift = [](int value) { return std::min(255, value * 11 / 10 + 22); };
      line[x] = qRgb(lift(qRed(line[x])), lift(qGreen(line[x])), lift(qBlue(line[x])));
    }
  }
  return image;
}

QString writeTesseract(const QString& directory, const QByteArray& body) {
  const QString path = directory + QStringLiteral("/tesseract");
  QFile file(path);
  if (!file.open(QIODevice::WriteOnly)) return {};
  file.write("#!/bin/sh\n" + body);
  file.close();
  file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
  return path;
}

void writeSmallFile(const QString& path, const QByteArray& content) {
  QDir().mkpath(QFileInfo(path).absolutePath());
  QFile file(path);
  if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) file.write(content);
}

// PNGs in a scratch library, a fake ImageMagick first on PATH and a private
// metadata cache. The environment is restored when it goes away.
class MetadataSandbox {
public:
  // The script's body runs after `records`, a shell function that prints a
  // dated record for every file it was given.
  explicit MetadataSandbox(const QByteArray& body) {
    for (const char* name : kNames) m_saved.append(qgetenv(name));
    QDir().mkpath(bin());
    QDir().mkpath(media());
    QFile magick(bin() + QStringLiteral("/magick"));
    if (magick.open(QIODevice::WriteOnly)) {
      magick.write("#!/bin/sh\n"
                   "records() {\n"
                   "  index=0\n"
                   "  while [ \"$#\" -gt 0 ]; do\n"
                   "    if [ \"$1\" = -format ] && [ \"$#\" -ge 3 ]; then\n"
                   "      printf '\\036OMAROLL_DATE:%s\\n2020:05:06 07:08:09\\n\\n' \"$index\"\n"
                   "      index=$((index + 1))\n"
                   "      shift 3\n"
                   "    else\n"
                   "      shift\n"
                   "    fi\n"
                   "  done\n"
                   "}\n" +
                   body);
      magick.close();
      magick.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                            QFileDevice::ExeOwner);
    }
    qputenv("PATH", (bin() + QStringLiteral(":/usr/bin:/bin")).toUtf8());
    qputenv("XDG_CACHE_HOME", m_dir.filePath(QStringLiteral("cache")).toUtf8());
    qputenv("OMAROLL_METADATA_LOG", file(QStringLiteral("probe.log")).toUtf8());
    for (const char* name : {"XDG_PICTURES_DIR", "XDG_VIDEOS_DIR", "XDG_DOWNLOAD_DIR",
                             "OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR", "OMARCHY_SCREENRECORD_DIR"}) {
      qputenv(name, media().toUtf8());
    }
  }
  ~MetadataSandbox() {
    for (int index = 0; index < static_cast<int>(std::size(kNames)); ++index) {
      const QByteArray& value = m_saved.at(index);
      value.isNull() ? qunsetenv(kNames[index]) : qputenv(kNames[index], value);
    }
  }
  [[nodiscard]] bool valid() const { return m_dir.isValid(); }
  [[nodiscard]] QString bin() const { return m_dir.filePath(QStringLiteral("bin")); }
  [[nodiscard]] QString media() const { return m_dir.filePath(QStringLiteral("media")); }
  [[nodiscard]] QString file(const QString& name) const { return m_dir.filePath(name); }
  [[nodiscard]] QByteArray log() const {
    QFile log(file(QStringLiteral("probe.log")));
    return log.open(QIODevice::ReadOnly) ? log.readAll() : QByteArray();
  }
  QStringList addImages(int count, const QString& folder = {}) {
    static const QByteArray png = [] {
      QImage image(4, 4, QImage::Format_RGB32);
      image.fill(Qt::white);
      QByteArray bytes;
      QBuffer buffer(&bytes);
      buffer.open(QIODevice::WriteOnly);
      image.save(&buffer, "PNG");
      return bytes;
    }();
    const QString directory = folder.isEmpty() ? media() : media() + QLatin1Char('/') + folder;
    QStringList paths;
    for (int index = 0; index < count; ++index) {
      const QString path =
          directory + QStringLiteral("/photo %1.png").arg(index, 4, 10, QLatin1Char('0'));
      writeSmallFile(path, png);
      paths.append(path);
    }
    return paths;
  }

private:
  static constexpr const char* kNames[] = {
      "PATH", "XDG_CACHE_HOME", "OMAROLL_METADATA_LOG", "XDG_PICTURES_DIR", "XDG_VIDEOS_DIR",
      "XDG_DOWNLOAD_DIR", "OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR", "OMARCHY_SCREENRECORD_DIR"};
  QTemporaryDir m_dir;
  QList<QByteArray> m_saved;
};

// A small PNG to hang keywords from files on.
QString embeddedFixture(const QTemporaryDir& dir, const QString& name) {
  const QString path = dir.filePath(name);
  QDir().mkpath(QFileInfo(path).absolutePath());
  QImage image(6, 6, QImage::Format_RGB32);
  image.fill(QColor::fromRgb(qHash(name)));
  image.save(path, "PNG");
  return path;
}

// Values the index would hand over for |path|, with the file's identity.
AppSettings::EmbeddedUpdate embeddedUpdate(const QString& path, const QStringList& keywords, int rating = 0,
                                           const QString& caption = {}) {
  AppSettings::EmbeddedUpdate update;
  update.path = path;
  update.values.keywords = keywords;
  update.values.rating = rating;
  update.values.caption = caption;
  struct stat status {};
  if (::stat(QFile::encodeName(path).constData(), &status) == 0) {
    update.values.bytes = status.st_size;
    update.values.modified = QFileInfo(path).lastModified().toMSecsSinceEpoch();
    update.values.device = status.st_dev;
    update.values.inode = status.st_ino;
  }
  return update;
}

// An XMP sidecar as Lightroom writes one: a hierarchical keyword ("A|B"), a
// rating and a description.
QByteArray sidecarPacket(const QString& hierarchical, int rating, const QByteArray& description) {
  QByteArray packet =
      "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
      "<rdf:Description rdf:about=\"\" xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\""
      " xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:lr=\"http://ns.adobe.com/lightroom/1.0/\"";
  if (rating > 0) packet += " xmp:Rating=\"" + QByteArray::number(rating) + "\"";
  packet += "><lr:hierarchicalSubject><rdf:Bag><rdf:li>" + hierarchical.toUtf8() +
            "</rdf:li></rdf:Bag></lr:hierarchicalSubject>";
  if (!description.isEmpty())
    packet += "<dc:description><rdf:Alt><rdf:li xml:lang=\"x-default\">" + description +
              "</rdf:li></rdf:Alt></dc:description>";
  packet += "</rdf:Description></rdf:RDF></x:xmpmeta>";
  return packet;
}

// Builders for the embedded XMP and IPTC tests.
QByteArray xmpDocument(const QByteArray& attributes, const QByteArray& body) {
  return QByteArrayLiteral("<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n"
                           "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">"
                           "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
                           "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
                           "xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\" "
                           "xmlns:lr=\"http://ns.adobe.com/lightroom/1.0/\" "
                           "xmlns:digiKam=\"http://www.digikam.org/ns/1.0/\" ") +
         attributes + ">" + body +
         QByteArrayLiteral("</rdf:Description></rdf:RDF></x:xmpmeta>\n<?xpacket end=\"w\"?>");
}

QByteArray rdfItems(const char* container, const QList<QByteArray>& items) {
  QByteArray out = QByteArray("<rdf:") + container + ">";
  for (const QByteArray& item : items) out += "<rdf:li>" + item + "</rdf:li>";
  return out + "</rdf:" + container + ">";
}

QByteArray bigEndian16(int value) {
  QByteArray out(2, '\0');
  qToBigEndian<quint16>(quint16(value), out.data());
  return out;
}

QByteArray bigEndian32(quint32 value) {
  QByteArray out(4, '\0');
  qToBigEndian<quint32>(value, out.data());
  return out;
}

QByteArray iptcRecord(int record, int dataset, const QByteArray& value) {
  return QByteArray(1, '\x1C') + char(record) + char(dataset) + bigEndian16(int(value.size())) + value;
}

// A Photoshop image resource block holding IPTC as resource 0x0404.
QByteArray photoshopIptc(const QByteArray& iptc) {
  QByteArray out = "8BIM" + bigEndian16(0x0404) + QByteArray(2, '\0') + bigEndian32(quint32(iptc.size())) + iptc;
  if (iptc.size() % 2) out += '\0';
  return out;
}

QByteArray jpegSegment(int marker, const QByteArray& data) {
  return QByteArray(1, '\xFF') + char(marker) + bigEndian16(int(data.size()) + 2) + data;
}

QByteArray jpegXmpSegment(const QByteArray& xmp) {
  return jpegSegment(0xE1, QByteArrayLiteral("http://ns.adobe.com/xap/1.0/\0") + xmp);
}

QByteArray jpegIptcSegment(const QByteArray& iptc) {
  return jpegSegment(0xED, QByteArrayLiteral("Photoshop 3.0\0") + photoshopIptc(iptc));
}

QByteArray encodedImage(const char* format) {
  QImage image(8, 8, QImage::Format_RGB32);
  image.fill(Qt::darkCyan);
  QByteArray bytes;
  QBuffer buffer(&bytes);
  buffer.open(QIODevice::WriteOnly);
  image.save(&buffer, format);
  return bytes;
}

// A real JPEG from Qt with |segments| spliced in after SOI.
QByteArray jpegWith(const QByteArray& segments) {
  QByteArray jpeg = encodedImage("JPEG");
  jpeg.insert(2, segments);
  return jpeg;
}

QByteArray pngChunk(const QByteArray& type, const QByteArray& data) {
  return bigEndian32(quint32(data.size())) + type + data + QByteArray(4, '\0');
}

// A real PNG from Qt with an XMP iTXt chunk after IHDR.
QByteArray pngWithXmp(const QByteArray& xmp, bool compressed) {
  QByteArray png = encodedImage("PNG");
  const QByteArray text = compressed ? qCompress(xmp).mid(4) : xmp;
  const QByteArray data = QByteArrayLiteral("XML:com.adobe.xmp\0") + char(compressed ? 1 : 0) +
                          QByteArrayLiteral("\0\0\0") + text;
  png.insert(8 + 25, pngChunk("iTXt", data));
  return png;
}

QByteArray webpWithXmp(const QByteArray& xmp) {
  const auto chunk = [](const QByteArray& fourcc, const QByteArray& data) {
    QByteArray size(4, '\0');
    qToLittleEndian<quint32>(quint32(data.size()), size.data());
    return fourcc + size + data + (data.size() % 2 ? QByteArray(1, '\0') : QByteArray());
  };
  const QByteArray body = "WEBP" + chunk("VP8X", QByteArray(10, '\0')) + chunk("XMP ", xmp);
  QByteArray size(4, '\0');
  qToLittleEndian<quint32>(quint32(body.size()), size.data());
  return "RIFF" + size + body;
}

// A TIFF whose IFD0 holds only tag 700 (XMP) and tag 33723 (IPTC). The
// big-endian one stores IPTC as LONGs, as Photoshop does.
QByteArray tiffWith(bool big, const QByteArray& xmp, QByteArray iptc) {
  const auto u16 = [big](int value) {
    QByteArray out(2, '\0');
    big ? qToBigEndian<quint16>(quint16(value), out.data()) : qToLittleEndian<quint16>(quint16(value), out.data());
    return out;
  };
  const auto u32 = [big](quint32 value) {
    QByteArray out(4, '\0');
    big ? qToBigEndian<quint32>(value, out.data()) : qToLittleEndian<quint32>(value, out.data());
    return out;
  };
  if (big) iptc += QByteArray((4 - iptc.size() % 4) % 4, '\0');
  const quint32 xmpAt = 8 + 2 + 2 * 12 + 4;
  const quint32 iptcAt = xmpAt + quint32(xmp.size()) + quint32(xmp.size() % 2);
  QByteArray out = big ? QByteArrayLiteral("MM\0*") : QByteArrayLiteral("II*\0");
  out += u32(8) + u16(2);
  out += u16(700) + u16(7) + u32(quint32(xmp.size())) + u32(xmpAt);
  out += u16(33723) + (big ? u16(4) + u32(quint32(iptc.size() / 4)) : u16(7) + u32(quint32(iptc.size())));
  out += u32(iptcAt) + u32(0);
  out += xmp;
  if (xmp.size() % 2) out += '\0';
  return out + iptc;
}

void writeBytes(const QString& path, const QByteArray& bytes) {
  QFile file(path);
  QVERIFY(file.open(QIODevice::WriteOnly));
  QCOMPARE(file.write(bytes), bytes.size());
}

} // namespace

class OmarollTest : public QObject {
  Q_OBJECT

private slots:
  void playbackEnvironment_data() {
    QTest::addColumn<bool>("decodeSet");
    QTest::addColumn<QString>("decode");
    QTest::addColumn<bool>("encodeSet");
    QTest::addColumn<QString>("encode");
    QTest::addColumn<bool>("cudaAvailable");
    QTest::newRow("nvidia-defaults") << false << QString() << false << QString() << true;
    QTest::newRow("no-cuda-defaults") << false << QString() << false << QString() << false;
    QTest::newRow("custom-decoder") << true << QStringLiteral("vulkan") << false << QString() << false;
    QTest::newRow("explicit-cuda") << true << QStringLiteral("cuda") << false << QString() << false;
    QTest::newRow("custom-encoder") << false << QString() << true << QStringLiteral("vaapi") << false;
    QTest::newRow("software") << true << QStringLiteral(",") << true << QStringLiteral(",") << false;
    QTest::newRow("explicit-empty") << true << QStringLiteral("") << true << QStringLiteral("") << false;
  }

  // A direct video launch checks the driver and loads the backend on a
  // worker. Its answer must be the one the window thread would have found.
  void videoWarmupAnswersAsTheDirectCheck() {
    const bool chosen = videoPlaybackEnvironment().inherited().contains(
        QStringLiteral("QT_FFMPEG_DECODING_HW_DEVICE_TYPES"));
    const bool expected = !chosen && VideoPlaybackEnvironment::cudaDriverAvailable();
    QVERIFY(!VideoWarmup::started());
    VideoWarmup::start();
    VideoWarmup::start(); // once only
    QVERIFY(VideoWarmup::started());
    QCOMPARE(VideoWarmup::cudaDriverAvailable(), expected);
    QVERIFY(QThreadPool::globalInstance()->waitForDone(30000));
    const QString backend = QLibraryInfo::path(QLibraryInfo::PluginsPath)
                            + QStringLiteral("/multimedia/libffmpegmediaplugin.so");
    if (QFileInfo::exists(backend)) {
      // Resident without loading it here.
      void* handle = dlopen(QFile::encodeName(backend).constData(), RTLD_NOW | RTLD_NOLOAD);
      QVERIFY2(handle, dlerror());
      dlclose(handle);
    }
  }

  void cudaPrecheckRejectsMissingPrerequisites() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString marker = directory.filePath(QStringLiteral("driver-marker"));
    const QString library = directory.filePath(QStringLiteral("missing.so"));
    QVERIFY(!VideoPlaybackEnvironment::cudaDriverAvailable(marker, library));
    QFile file(marker);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.close();
    QVERIFY(!VideoPlaybackEnvironment::cudaDriverAvailable(marker, library));
  }

  void playbackEnvironment() {
    QFETCH(bool, decodeSet);
    QFETCH(QString, decode);
    QFETCH(bool, encodeSet);
    QFETCH(QString, encode);
    QFETCH(bool, cudaAvailable);
    const QString decodeKey = QStringLiteral("QT_FFMPEG_DECODING_HW_DEVICE_TYPES");
    const QString encodeKey = QStringLiteral("QT_FFMPEG_ENCODING_HW_DEVICE_TYPES");
    QProcessEnvironment inherited;
    inherited.insert(QStringLiteral("PULSE_SERVER"), QStringLiteral("unix:/nonexistent"));
    if (decodeSet) inherited.insert(decodeKey, decode);
    if (encodeSet) inherited.insert(encodeKey, encode);
    const VideoPlaybackEnvironment policy(inherited);
    auto playback = policy.playbackEnvironment(cudaAvailable);
#ifdef Q_OS_LINUX
    const QString defaultDecode = cudaAvailable ? QStringLiteral("cuda,vaapi") : QStringLiteral("vaapi");
    QCOMPARE(playback.value(decodeKey), decodeSet ? decode : defaultDecode);
    QCOMPARE(playback.value(encodeKey), encodeSet ? encode : QStringLiteral(","));
#else
    QCOMPARE(playback, inherited);
#endif
    // Preserve later safety/profile settings, while child apps receive the
    // original hardware overrides, including unset versus explicitly empty.
    playback.insert(QStringLiteral("PIPEWIRE_REMOTE"), QStringLiteral("omaroll-no-audio"));
    // A launcher's activation token is never handed on.
    playback.insert(QStringLiteral("XDG_ACTIVATION_TOKEN"), QStringLiteral("spent"));
    const auto external = policy.externalEnvironment(playback);
    QVERIFY(!external.contains(QStringLiteral("XDG_ACTIVATION_TOKEN")));
    QCOMPARE(external.contains(decodeKey), decodeSet);
    QCOMPARE(external.contains(encodeKey), encodeSet);
    if (decodeSet) QCOMPARE(external.value(decodeKey), decode);
    if (encodeSet) QCOMPARE(external.value(encodeKey), encode);
    QCOMPARE(external.value(QStringLiteral("PULSE_SERVER")), QStringLiteral("unix:/nonexistent"));
    QCOMPARE(external.value(QStringLiteral("PIPEWIRE_REMOTE")), QStringLiteral("omaroll-no-audio"));
  }

  // Settings and the thumbnail cache both write to the home directory. Point
  // them at a scratch tree so a test run cannot touch a real library's marks.
  void initTestCase() {
    QVERIFY(m_scratch.isValid());
#if defined(__SANITIZE_THREAD__) || (defined(__has_feature) && __has_feature(thread_sanitizer))
    // TSan's thread registry aborts (a CHECK in ThreadRegistry::CreateThread)
    // when the global pool retires a thread and a new one reuses its id. Keep
    // pool threads alive under TSan; the work they run is unchanged.
    QThreadPool::globalInstance()->setExpiryTimeout(-1);
#endif
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       m_scratch.filePath(QStringLiteral("config")));
    QVERIFY(qputenv("XDG_CACHE_HOME", m_scratch.filePath(QStringLiteral("cache")).toUtf8()));
    QVERIFY(qputenv("XDG_DATA_HOME", m_scratch.filePath(QStringLiteral("data")).toUtf8()));
  }

  void primaryDefaultsPreserveExistingProfilesAndFreshRestarts() {
    QTemporaryDir profiles;
    QVERIFY(profiles.isValid());
    const auto restoreProfile = qScopeGuard([this] {
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, profiles.filePath("fresh"));
    {
      AppSettings fresh;
      QCOMPARE(fresh.imagePrimaryAction(), QStringLiteral("preview"));
      QCOMPARE(fresh.videoPrimaryAction(), QStringLiteral("preview"));
      fresh.setTileWidth(320);
    }
    {
      AppSettings restarted;
      QCOMPARE(restarted.imagePrimaryAction(), QStringLiteral("preview"));
      QCOMPARE(restarted.videoPrimaryAction(), QStringLiteral("preview"));
    }
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, profiles.filePath("existing"));
    {
      QSettings stored(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("omaroll"), QStringLiteral("omaroll"));
      stored.setValue(QStringLiteral("view/tileWidth"), 320);
    }
    {
      AppSettings existing;
      QCOMPARE(existing.imagePrimaryAction(), QStringLiteral("matte"));
      QCOMPARE(existing.videoPrimaryAction(), QStringLiteral("trim"));
      existing.setImagePrimaryAction(QStringLiteral("edit"));
      existing.setVideoPrimaryAction(QStringLiteral("play"));
    }
    {
      AppSettings explicitPreferences;
      QCOMPARE(explicitPreferences.imagePrimaryAction(), QStringLiteral("edit"));
      QCOMPARE(explicitPreferences.videoPrimaryAction(), QStringLiteral("play"));
    }
    // `--install-window-rules` before the first launch writes one key; the
    // profile is still new.
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, profiles.filePath("rules-first"));
    QVERIFY(AppSettings::endWindowRulesOfferOnDisk());
    QVERIFY(AppSettings::windowRulesOfferDismissedOnDisk());
    {
      AppSettings rulesFirst;
      QCOMPARE(rulesFirst.imagePrimaryAction(), QStringLiteral("preview"));
      QCOMPARE(rulesFirst.videoPrimaryAction(), QStringLiteral("preview"));
      QVERIFY(rulesFirst.windowRulesOfferDismissed());
    }
    // The command line leaves a damaged settings file alone, as the app does.
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, profiles.filePath("damaged"));
    QVERIFY(QDir().mkpath(profiles.filePath("damaged/omaroll")));
    const QString damagedIni = profiles.filePath("damaged/omaroll/omaroll.ini");
    // The second is only found once Qt parses the later section.
    for (const QByteArray& bad : {QByteArray("[library]\nsortMode=3\n[truncated\n"),
                                  QByteArray("[library]\nsortMode=3\n[view]\nbroken line\n")}) {
      {
        QFile damaged(damagedIni);
        QVERIFY(damaged.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(damaged.write(bad), bad.size());
      }
      QVERIFY(!AppSettings::endWindowRulesOfferOnDisk());
      QFile untouched(damagedIni);
      QVERIFY(untouched.open(QIODevice::ReadOnly));
      QCOMPARE(untouched.readAll(), bad);
    }
  }

  void singleInstanceForwardsTheOpenedPath() {
    const QString server = QStringLiteral("omaroll-test-%1-%2")
                               .arg(QCoreApplication::applicationPid())
                               .arg(QRandomGenerator::global()->generate());
    SingleInstance first(server);
    QCOMPARE(first.claimOrNotify(), SingleInstance::Result::Primary);
    QSignalSpy activation(&first, &SingleInstance::activationRequested);

    const QString path = QStringLiteral("/tmp/a strange # capture.png");
    auto forwarded = notifyInstance(server, {path});
    QTRY_VERIFY(forwarded.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready);
    QCOMPARE(forwarded.get(), SingleInstance::Result::Forwarded);
    QTRY_COMPARE_WITH_TIMEOUT(activation.size(), 1, 1000);
    QCOMPARE(activation.first().first().toStringList(), QStringList{path});
  }

  // The launcher's XDG activation token goes with the request, and is in the
  // running instance's environment while it handles it, where Qt's Wayland
  // plugin takes it for requestActivate().
  void singleInstanceForwardsTheActivationToken() {
    const QByteArray saved = qgetenv("XDG_ACTIVATION_TOKEN");
    const auto restore = qScopeGuard([&] {
      saved.isNull() ? qunsetenv("XDG_ACTIVATION_TOKEN") : qputenv("XDG_ACTIVATION_TOKEN", saved);
    });
    QStringList paths, skipped;
    bool library = false;
    qint64 start = -1;
    QString token;
    QVERIFY(SingleInstance::parseFrame(R"({"paths":[],"activationToken":"Hypr_1-2.3"})", paths,
                                       library, start, skipped, token));
    QCOMPARE(token, QStringLiteral("Hypr_1-2.3"));
    // An odd token is dropped, and the files still open.
    QVERIFY(SingleInstance::parseFrame(R"({"paths":["/a.png"],"activationToken":"a b"})", paths,
                                       library, start, skipped, token));
    QVERIFY(token.isEmpty());
    QCOMPARE(paths, QStringList{"/a.png"});
    QVERIFY(!SingleInstance::parseFrame(R"({"paths":[],"activationToken":7})", paths, library,
                                        start, skipped, token));

    const QString server = QStringLiteral("omaroll-token-%1-%2")
                               .arg(QCoreApplication::applicationPid())
                               .arg(QRandomGenerator::global()->generate());
    SingleInstance first(server);
    QCOMPARE(first.claimOrNotify(), SingleInstance::Result::Primary);
    QStringList seen;
    connect(&first, &SingleInstance::activationRequested, this,
            [&seen] { seen << qEnvironmentVariable("XDG_ACTIVATION_TOKEN"); });
    qunsetenv("XDG_ACTIVATION_TOKEN");
    const auto send = [&](const QByteArray& frame) {
      auto* socket = new QLocalSocket(this);
      socket->connectToServer(server);
      QVERIFY(socket->waitForConnected(1000));
      socket->write(frame);
      socket->flush();
      connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
    };
    send(R"({"paths":[],"activationToken":"from-launcher"})" "\n");
    QTRY_COMPARE(seen.size(), 1);
    QCOMPARE(seen.last(), QStringLiteral("from-launcher"));
    // Gone once the request is handled, whether or not a window used it.
    QVERIFY(qEnvironmentVariableIsEmpty("XDG_ACTIVATION_TOKEN"));
    // A request without one leaves no stale token behind.
    send(R"({"paths":[]})" "\n");
    QTRY_COMPARE(seen.size(), 2);
    QCOMPARE(seen.last(), QString());

    // Sending: the token in this launch's environment is in the frame.
    QLocalServer raw;
    const QString rawName = server + QStringLiteral("-raw");
    QVERIFY(raw.listen(rawName));
    qputenv("XDG_ACTIVATION_TOKEN", "launch-token");
    auto forwarded = notifyInstance(rawName, {QStringLiteral("/tmp/b.png")});
    QTRY_VERIFY(raw.hasPendingConnections());
    QLocalSocket* incoming = raw.nextPendingConnection();
    QTRY_VERIFY(incoming->canReadLine());
    QVERIFY(SingleInstance::parseFrame(incoming->readLine(), paths, library, start, skipped, token));
    QCOMPARE(token, QStringLiteral("launch-token"));
    incoming->write("accepted\n");
    incoming->flush();
    QTRY_VERIFY(forwarded.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready);
    QCOMPARE(forwarded.get(), SingleInstance::Result::Forwarded);
  }

  void singleInstanceForwardsMultiplePaths() {
    const QString server = QStringLiteral("omaroll-selection-%1").arg(QCoreApplication::applicationPid());
    SingleInstance first(server);
    QCOMPARE(first.claimOrNotify(), SingleInstance::Result::Primary);
    QSignalSpy activation(&first, &SingleInstance::activationRequested);
    const QStringList paths{QStringLiteral("/tmp/one folder/a # 雪.png"),
                            QStringLiteral("/tmp/other folder/b.webp"),
                            QStringLiteral("/tmp/one folder/c.gif")};
    auto forwarded = notifyInstance(server, paths);
    QTRY_VERIFY(forwarded.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready);
    QCOMPARE(forwarded.get(), SingleInstance::Result::Forwarded);
    QTRY_COMPARE(activation.size(), 1);
    QCOMPARE(activation.first().first().toStringList(), paths);
    auto activated = notifyInstance(server);
    QTRY_VERIFY(activated.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready);
    QCOMPARE(activated.get(), SingleInstance::Result::Forwarded);
    QTRY_COMPARE(activation.size(), 2);
    QVERIFY(activation.last().first().toStringList().isEmpty());
  }

  void singleInstanceRejectsInvalidFrames_data() {
    QTest::addColumn<QByteArray>("frame");
    QTest::newRow("oversized") << QByteArray(1024 * 1024 + 1, 'x');
    QTest::newRow("oversized-line") << (QByteArray(1024 * 1024 + 1, 'x') + '\n');
    QTest::newRow("invalid-json") << QByteArray("not json\n");
    QTest::newRow("invalid-path") << QByteArray("{\"paths\":[42]}\n");
    QTest::newRow("invalid-start") << QByteArray("{\"paths\":[],\"startMs\":\"1\"}\n");
    QTest::newRow("fractional-start") << QByteArray("{\"paths\":[],\"startMs\":1.5}\n");
    QTest::newRow("invalid-skipped") << QByteArray("{\"paths\":[],\"skipped\":[42]}\n");
    QTest::newRow("invalid-library") << QByteArray("{\"paths\":[],\"library\":42}\n");
    QTest::newRow("trailing-frame") << QByteArray("{\"paths\":[]}\n{\"paths\":[]}\n");
    QTest::newRow("too-many-paths") << (QJsonDocument(QJsonObject{
        {QStringLiteral("paths"), QJsonArray::fromStringList(QStringList(4097, QStringLiteral("/tmp/a.png")))}})
        .toJson(QJsonDocument::Compact) + '\n');
  }

  void singleInstanceRejectsInvalidFrames() {
    QFETCH(QByteArray, frame);
    const QString server = QStringLiteral("omaroll-invalid-%1").arg(QCoreApplication::applicationPid());
    SingleInstance first(server);
    QCOMPARE(first.claimOrNotify(), SingleInstance::Result::Primary);
    QSignalSpy activation(&first, &SingleInstance::activationRequested);
    QLocalSocket sender;
    sender.connectToServer(server);
    QVERIFY(sender.waitForConnected());
    sender.write(frame);
    sender.flush();
    QTRY_COMPARE_WITH_TIMEOUT(sender.state(), QLocalSocket::UnconnectedState, 2000);
    QVERIFY(sender.readAll().isEmpty());
    QVERIFY(activation.isEmpty());
    auto valid = notifyInstance(server, {QStringLiteral("/tmp/still-works.png")});
    QTRY_VERIFY(valid.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready);
    QCOMPARE(valid.get(), SingleInstance::Result::Forwarded);
    QCOMPARE(activation.size(), 1);
  }

  void singleInstanceBoundsIdleAndActivePeers() {
    const QString server = QStringLiteral("omaroll-peers-%1").arg(QCoreApplication::applicationPid());
    SingleInstance first(server);
    QCOMPARE(first.claimOrNotify(), SingleInstance::Result::Primary);
    QSignalSpy activation(&first, &SingleInstance::activationRequested);
    QList<QLocalSocket*> peers;
    const auto cleanup = qScopeGuard([&] { qDeleteAll(peers); });
    for (int index = 0; index < 16; ++index) {
      auto* peer = new QLocalSocket;
      peers.append(peer);
      peer->connectToServer(server);
      QVERIFY(peer->waitForConnected());
      peer->write("{");
      peer->flush();
      QTest::qWait(10);
    }
    QLocalSocket excess;
    excess.connectToServer(server);
    QVERIFY(excess.waitForConnected());
    QTRY_COMPARE_WITH_TIMEOUT(excess.state(), QLocalSocket::UnconnectedState, 1000);
    QTRY_VERIFY_WITH_TIMEOUT(std::all_of(peers.cbegin(), peers.cend(), [](const auto* peer) {
      return peer->state() == QLocalSocket::UnconnectedState;
    }), 6000);
    QVERIFY(activation.isEmpty());
    auto valid = notifyInstance(server);
    QTRY_VERIFY(valid.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready);
    QCOMPARE(valid.get(), SingleInstance::Result::Forwarded);
  }

  void singleInstanceReleasesDisconnectedPeer() {
    const QString server = QStringLiteral("omaroll-disconnect-%1").arg(QCoreApplication::applicationPid());
    SingleInstance first(server);
    QCOMPARE(first.claimOrNotify(), SingleInstance::Result::Primary);
    QSignalSpy activation(&first, &SingleInstance::activationRequested);
    for (int index = 0; index < 32; ++index) {
      QLocalSocket peer;
      peer.connectToServer(server);
      QVERIFY(peer.waitForConnected());
      peer.write("{");
      peer.flush();
      QTest::qWait(5);
      peer.abort();
      QTest::qWait(5);
    }
    QVERIFY(activation.isEmpty());
    auto valid = notifyInstance(server);
    QTRY_VERIFY(valid.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready);
    QCOMPARE(valid.get(), SingleInstance::Result::Forwarded);
  }

  void singleInstanceRequiresAcknowledgement_data() {
    QTest::addColumn<bool>("disconnect");
    QTest::addColumn<bool>("stalledWrite");
    QTest::newRow("no-ack") << false << false;
    QTest::newRow("disconnected-owner") << true << false;
    QTest::newRow("stalled-write") << false << true;
  }

  void singleInstanceRequiresAcknowledgement() {
    QFETCH(bool, disconnect);
    QFETCH(bool, stalledWrite);
    const QString name = QStringLiteral("omaroll-no-ack-%1").arg(QCoreApplication::applicationPid());
    QLocalServer owner;
    QVERIFY(owner.listen(name));
    QLocalSocket* peer = nullptr;
    connect(&owner, &QLocalServer::newConnection, &owner, [&] {
      peer = owner.nextPendingConnection();
      if (stalledWrite) peer->setReadBufferSize(1);
      if (disconnect) peer->abort();
    });
    auto result = notifyInstance(name, {stalledWrite ? QString(450000, QLatin1Char('x'))
                                                    : QStringLiteral("/tmp/a.png")});
    QTRY_VERIFY(peer != nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(result.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready, 6500);
    QCOMPARE(result.get(), SingleInstance::Result::Error);
    if (stalledWrite) QCOMPARE(peer->bytesAvailable(), qint64(1));
    // Failed forwarding must leave the live owner's endpoint reachable.
    owner.disconnect(&owner);
    QLocalSocket probe;
    probe.connectToServer(name);
    QVERIFY(probe.waitForConnected());
  }

  void singleInstanceDoesNotReplaceALockedOwner() {
    const QString name = QStringLiteral("omaroll-busy-%1").arg(QCoreApplication::applicationPid());
    SingleInstance owner(name);
    QCOMPARE(owner.claimOrNotify(), SingleInstance::Result::Primary);
    // Do not pump the owner event loop while the sender waits for its ACK.
    auto failed = notifyInstance(name);
    QCOMPARE(failed.get(), SingleInstance::Result::Error);
    auto recovered = notifyInstance(name);
    QTRY_VERIFY(recovered.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready);
    QCOMPARE(recovered.get(), SingleInstance::Result::Forwarded);
  }

  void singleInstanceRunsWithoutAWritableTemporaryDirectory() {
    const QByteArray previous = qgetenv("TMPDIR");
    qputenv("TMPDIR", "/nonexistent/omaroll-test");
    SingleInstance instance(QStringLiteral("omaroll-no-tmp-%1").arg(QCoreApplication::applicationPid()));
    const auto result = instance.claimOrNotify();
    if (previous.isNull()) {
      qunsetenv("TMPDIR");
    } else {
      qputenv("TMPDIR", previous);
    }
    QCOMPARE(result, SingleInstance::Result::Primary);
  }

  void singleInstanceSeparatesSessions_data() {
    QTest::addColumn<int>("mode");
    QTest::newRow("absolute-wayland-display") << 0;
    QTest::newRow("same-display-different-runtime") << 1;
    QTest::newRow("different-x11-displays") << 2;
  }

  void singleInstanceSeparatesSessions() {
    QFETCH(int, mode);
    QTemporaryDir firstRuntime;
    QTemporaryDir secondRuntime;
    QVERIFY(firstRuntime.isValid());
    QVERIFY(secondRuntime.isValid());
    const QByteArray oldRuntime = qgetenv("XDG_RUNTIME_DIR");
    const QByteArray oldWayland = qgetenv("WAYLAND_DISPLAY");
    const QByteArray oldDisplay = qgetenv("DISPLAY");
    const auto restore = qScopeGuard([&] {
      oldRuntime.isNull() ? qunsetenv("XDG_RUNTIME_DIR") : qputenv("XDG_RUNTIME_DIR", oldRuntime);
      oldWayland.isNull() ? qunsetenv("WAYLAND_DISPLAY") : qputenv("WAYLAND_DISPLAY", oldWayland);
      oldDisplay.isNull() ? qunsetenv("DISPLAY") : qputenv("DISPLAY", oldDisplay);
    });
    qputenv("XDG_RUNTIME_DIR", firstRuntime.path().toUtf8());
    if (mode == 2) {
      qunsetenv("WAYLAND_DISPLAY");
      qputenv("DISPLAY", ":101");
    } else {
      qputenv("WAYLAND_DISPLAY", mode == 0 ? firstRuntime.filePath("wayland-0").toUtf8()
                                            : QByteArray("wayland-test-session"));
    }
    SingleInstance first;
    QCOMPARE(first.claimOrNotify(), SingleInstance::Result::Primary);
    auto forwarded = notifyInstance({});
    QTRY_VERIFY(forwarded.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready);
    QCOMPARE(forwarded.get(), SingleInstance::Result::Forwarded);
    if (mode == 2) qputenv("DISPLAY", ":102");
    else qputenv("XDG_RUNTIME_DIR", secondRuntime.path().toUtf8());
    SingleInstance otherSession;
    QCOMPARE(otherSession.claimOrNotify(), SingleInstance::Result::Primary);
  }

  void singleInstanceArbitratesSimultaneousStarts() {
    const QString name = QStringLiteral("omaroll-start-race-%1").arg(QCoreApplication::applicationPid());
    QList<QProcess*> starts;
    const auto cleanup = qScopeGuard([&] { qDeleteAll(starts); });
    for (int index = 0; index < 12; ++index) {
      auto* process = new QProcess;
      starts.append(process);
      process->start(QCoreApplication::applicationFilePath(), {QStringLiteral("--ipc-peer"), name});
    }
    QTRY_VERIFY_WITH_TIMEOUT(std::all_of(starts.cbegin(), starts.cend(), [](const auto* process) {
      return process->state() == QProcess::NotRunning;
    }), 10000);
    int primaries = 0;
    for (auto* process : starts) {
      QVERIFY2(process->exitCode() == 0, process->readAllStandardError().constData());
      if (process->readAllStandardOutput().contains("primary")) ++primaries;
    }
    QCOMPARE(primaries, 1);
  }

  void executableForwardsToALegacyInstance() {
    QTemporaryDir dir;
    const QString display = QFileInfo(dir.path()).fileName();
    QLocalServer legacy;
    QVERIFY(legacy.listen(QStringLiteral("omaroll-%1-%2").arg(getuid()).arg(display)));
    QProcess process;
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("WAYLAND_DISPLAY"), display);
    environment.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
    environment.insert(QStringLiteral("QT_FORCE_STDERR_LOGGING"), QStringLiteral("1"));
    process.setProcessEnvironment(environment);
    process.start(QCoreApplication::applicationDirPath() + QStringLiteral("/omaroll"), {});
    QTRY_VERIFY(legacy.hasPendingConnections());
    auto* peer = legacy.nextPendingConnection();
    QTRY_VERIFY(peer->canReadLine());
    QVERIFY(QJsonDocument::fromJson(peer->readLine()).isObject());
    peer->disconnectFromServer();
    QTRY_VERIFY_WITH_TIMEOUT(process.state() == QProcess::NotRunning, 7000);
    QCOMPARE(process.exitCode(), 0);
    QVERIFY(legacy.isListening());
  }

  void singleInstanceRejectsOversizedOutgoingRequests() {
    const QString name = QStringLiteral("omaroll-outgoing-%1").arg(QCoreApplication::applicationPid());
    SingleInstance instance(name);
    QCOMPARE(instance.claimOrNotify(QStringList(4097, QStringLiteral("/tmp/a.png"))),
             SingleInstance::Result::Error);
    QCOMPARE(instance.claimOrNotify({QString(1024 * 1024, QLatin1Char('x'))}),
             SingleInstance::Result::Error);
    QCOMPARE(instance.claimOrNotify(), SingleInstance::Result::Primary);
  }

  void singleInstanceKeepsItsEndpointInTheRuntimeDirectory() {
    QTemporaryDir runtime;
    QVERIFY(runtime.isValid());
    const QByteArray oldRuntime = qgetenv("XDG_RUNTIME_DIR");
    const QByteArray oldWayland = qgetenv("WAYLAND_DISPLAY");
    const auto restore = qScopeGuard([&] {
      SingleInstance::s_ownerOverride.reset();
      oldRuntime.isNull() ? qunsetenv("XDG_RUNTIME_DIR") : qputenv("XDG_RUNTIME_DIR", oldRuntime);
      oldWayland.isNull() ? qunsetenv("WAYLAND_DISPLAY") : qputenv("WAYLAND_DISPLAY", oldWayland);
    });
    const QByteArray display = "wayland-runtime-" + QByteArray::number(QCoreApplication::applicationPid());
    qputenv("XDG_RUNTIME_DIR", runtime.path().toUtf8());
    qputenv("WAYLAND_DISPLAY", display);
    // Where versions up to 1.20 listened: a predictable name in the shared
    // temporary directory.
    const QString older = QStringLiteral("omaroll-%1-%2").arg(getuid()).arg(QString::fromLatin1(
        QCryptographicHash::hash(runtime.path().toUtf8() + "\nwayland:" + display, QCryptographicHash::Sha256)
            .toHex()));
    const auto sockets = [](const QString& directory) {
      QStringList found;
      for (const QFileInfo& entry :
           QDir(directory).entryInfoList(QDir::Files | QDir::System | QDir::Hidden | QDir::NoDotAndDotDot)) {
        struct stat info {};
        if (::lstat(QFile::encodeName(entry.absoluteFilePath()).constData(), &info) == 0 && S_ISSOCK(info.st_mode)) {
          found.append(entry.fileName());
        }
      }
      return found;
    };
    {
      SingleInstance first;
      QCOMPARE(first.claimOrNotify(), SingleInstance::Result::Primary);
      const QStringList endpoints = sockets(runtime.path());
      QCOMPARE(endpoints.size(), 1);
      QVERIFY(endpoints.first().startsWith(QStringLiteral("omaroll-")));
      QVERIFY(!QFileInfo::exists(QDir::temp().filePath(older)));
      struct stat info {};
      QCOMPARE(::stat(QFile::encodeName(runtime.filePath(endpoints.first())).constData(), &info), 0);
      QCOMPARE(info.st_mode & 0077, mode_t(0));
      auto forwarded = notifyInstance({});
      QTRY_VERIFY(forwarded.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready);
      QCOMPARE(forwarded.get(), SingleInstance::Result::Forwarded);

      // An instance on its way out gives the endpoint up, and the next
      // launch takes over instead of waiting on it.
      first.release();
      QVERIFY(sockets(runtime.path()).isEmpty());
      SingleInstance next;
      QCOMPARE(next.claimOrNotify(), SingleInstance::Result::Primary);
      auto reached = notifyInstance({});
      QTRY_VERIFY(reached.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready);
      QCOMPARE(reached.get(), SingleInstance::Result::Forwarded);
    }

    // An older version still running in the temporary directory is reached.
    QLocalServer legacy;
    legacy.setSocketOptions(QLocalServer::UserAccessOption);
    QVERIFY(legacy.listen(older));
    int requests = 0;
    connect(&legacy, &QLocalServer::newConnection, &legacy, [&] {
      while (QLocalSocket* peer = legacy.nextPendingConnection()) {
        connect(peer, &QLocalSocket::readyRead, peer, [&requests, peer] {
          if (!peer->canReadLine()) return;
          ++requests;
          peer->write("accepted\n");
          peer->disconnectFromServer();
        });
        if (peer->canReadLine()) emit peer->readyRead();
      }
    });
    auto upgraded = notifyInstance({});
    QTRY_VERIFY(upgraded.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready);
    QCOMPARE(upgraded.get(), SingleInstance::Result::Forwarded);
    QCOMPARE(requests, 1);
    // Also while another launch holds this version's lock as it forwards
    // there: that launch never publishes an endpoint to wait on.
    {
      QLockFile busy(runtime.filePath(QStringLiteral("omaroll-") + older.section(QLatin1Char('-'), 2).left(32) +
                                      QStringLiteral(".lock")));
      busy.setStaleLockTime(0);
      QVERIFY(busy.tryLock());
      auto alongside = notifyInstance({});
      QTRY_VERIFY(alongside.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready);
      QCOMPARE(alongside.get(), SingleInstance::Result::Forwarded);
      QCOMPARE(requests, 2);
    }

    // The same socket made by another account is left alone: the launch
    // becomes the instance, and nothing is sent to it.
    SingleInstance::s_ownerOverride = getuid() + 1;
    SingleInstance launch;
    QCOMPARE(launch.claimOrNotify({QStringLiteral("/home/me/private.png")}), SingleInstance::Result::Primary);
    QTest::qWait(50);
    QCOMPARE(requests, 2);
  }

  void singleInstanceNeverForwardsToAnotherUsersEndpoint() {
    // With no runtime directory to use, the endpoint is in the shared
    // temporary directory, where another account can listen first.
    const QString name = QStringLiteral("omaroll-foreign-%1").arg(QCoreApplication::applicationPid());
    QLocalServer other;
    QVERIFY(other.listen(name));
    int connections = 0;
    connect(&other, &QLocalServer::newConnection, &other, [&] {
      while (QLocalSocket* peer = other.nextPendingConnection()) {
        ++connections;
        peer->deleteLater();
      }
    });
    const auto restore = qScopeGuard([] { SingleInstance::s_ownerOverride.reset(); });
    SingleInstance::s_ownerOverride = getuid() + 1;
    SingleInstance instance(name);
    // It starts, without single-instance, and tells that socket nothing.
    QCOMPARE(instance.claimOrNotify({QStringLiteral("/home/me/private.png")}), SingleInstance::Result::Primary);
    QTest::qWait(50);
    QCOMPARE(connections, 0);
    QVERIFY(other.isListening());
  }

  void singleInstanceRecoversAStaleEndpoint() {
    QTemporaryDir dir;
    const QString name = dir.filePath(QStringLiteral("stale.sock"));
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    QVERIFY(fd >= 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    const QByteArray path = QFile::encodeName(name);
    QVERIFY(path.size() < qsizetype(sizeof(address.sun_path)));
    memcpy(address.sun_path, path.constData(), size_t(path.size()));
    const int bound = ::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address));
    ::close(fd);
    QCOMPARE(bound, 0);
    SingleInstance recovered(name);
    QCOMPARE(recovered.claimOrNotify(), SingleInstance::Result::Primary);
    struct stat info{};
    QCOMPARE(::stat(path.constData(), &info), 0);
    QCOMPARE(info.st_mode & 0077, mode_t(0));
    QCOMPARE(info.st_mode & 0600, mode_t(0600));
    auto valid = notifyInstance(name);
    QTRY_VERIFY(valid.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready);
    QCOMPARE(valid.get(), SingleInstance::Result::Forwarded);
  }

  void unsupportedLaunchReportsAndNotifiesWithoutOpening() {
    QTemporaryDir dir;
    QFile notify(dir.filePath("notify-send"));
    QVERIFY(notify.open(QIODevice::WriteOnly));
    notify.write("#!/bin/sh\nprintf '%s\\n' \"$@\" > \"$OMAROLL_NOTIFY_LOG\"\n");
    notify.close();
    QVERIFY(notify.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    QFile input(dir.filePath("unsupported.txt"));
    QVERIFY(input.open(QIODevice::WriteOnly));
    input.write("ordinary text"); input.close();
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("PATH", dir.path() + ":" + env.value("PATH"));
    env.insert("OMAROLL_NOTIFY_LOG", dir.filePath("notification"));
    env.insert("QT_QPA_PLATFORM", "offscreen");
    env.insert("XDG_CONFIG_HOME", dir.path());
    QProcess process;
    process.setProcessEnvironment(env);
    process.start(QCoreApplication::applicationDirPath() + "/omaroll", {"--", input.fileName()});
    QVERIFY(process.waitForFinished(5000));
    QCOMPARE(process.exitCode(), 2);
    QVERIFY(process.readAllStandardError().contains("unsupported media file"));
    QFile log(dir.filePath("notification"));
    QVERIFY(log.open(QIODevice::ReadOnly));
    QVERIFY(log.readAll().contains(input.fileName().toUtf8()));
  }

  // A file manager launch has no terminal: a bad --start is said on screen.
  void invalidStartNotifies() {
    QTemporaryDir dir;
    QFile notify(dir.filePath("notify-send"));
    QVERIFY(notify.open(QIODevice::WriteOnly));
    notify.write("#!/bin/sh\nprintf '%s\\n' \"$@\" > \"$OMAROLL_NOTIFY_LOG\"\n");
    notify.close();
    QVERIFY(notify.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("PATH", dir.path() + ":" + env.value("PATH"));
    env.insert("OMAROLL_NOTIFY_LOG", dir.filePath("notification"));
    env.insert("QT_QPA_PLATFORM", "offscreen");
    env.insert("XDG_CONFIG_HOME", dir.path());
    QProcess process;
    process.setProcessEnvironment(env);
    process.start(QCoreApplication::applicationDirPath() + "/omaroll",
                  {"--start", "soon", "--", dir.filePath("clip.mp4")});
    QVERIFY(process.waitForFinished(5000));
    QCOMPARE(process.exitCode(), 2);
    QVERIFY(process.readAllStandardError().contains("Could not use --start soon"));
    QFile log(dir.filePath("notification"));
    QVERIFY(log.open(QIODevice::ReadOnly));
    const QByteArray said = log.readAll();
    QVERIFY2(said.contains("Omaroll\nCould not use --start soon: give seconds, mm:ss or hh:mm:ss"),
             said.constData());
  }

  // The --set-default record moved beside the settings; one left by an older
  // version moves with it, so --unset-default can still put things back.
  void mimeDefaultsRecordMovesBesideSettings() {
    QTemporaryDir dir;
    const auto oldConfig = qgetenv("XDG_CONFIG_HOME");
    const auto cleanup = qScopeGuard([&] {
      oldConfig.isNull() ? qunsetenv("XDG_CONFIG_HOME") : qputenv("XDG_CONFIG_HOME", oldConfig);
    });
    qputenv("XDG_CONFIG_HOME", dir.path().toUtf8());
    const QString expected = dir.filePath("omaroll/mime-defaults.ini");
    // Nothing to move: the path is beside the settings and nothing is made.
    QCOMPARE(MimeDefaults::recordPath(), expected);
    QVERIFY(!QFileInfo::exists(dir.filePath("Omaroll")));

    QVERIFY(QDir().mkpath(dir.filePath("Omaroll")));
    QFile legacy(dir.filePath("Omaroll/mime-defaults.ini"));
    QVERIFY(legacy.open(QIODevice::WriteOnly));
    const QByteArray record = "[General]\nimage%2Fpng=imv.desktop\n";
    legacy.write(record);
    legacy.close();
    QCOMPARE(MimeDefaults::recordPath(), expected);
    QFile moved(expected);
    QVERIFY(moved.open(QIODevice::ReadOnly));
    QCOMPARE(moved.readAll(), record);
    QVERIFY(!QFileInfo::exists(dir.filePath("Omaroll")));

    // A newer record wins; the old one, and anything beside it, is left alone.
    QVERIFY(QDir().mkpath(dir.filePath("Omaroll")));
    QVERIFY(legacy.open(QIODevice::WriteOnly));
    legacy.write("[General]\nimage%2Fpng=old.desktop\n");
    legacy.close();
    QCOMPARE(MimeDefaults::recordPath(), expected);
    moved.close();
    QVERIFY(moved.open(QIODevice::ReadOnly));
    QCOMPARE(moved.readAll(), record);
    QVERIFY(QFileInfo::exists(dir.filePath("Omaroll/mime-defaults.ini")));
  }

  void mimeDefaultsRestoreAndRemoveOnlyOmaroll() {
    QTemporaryDir dir;
    const auto oldConfig = qgetenv("XDG_CONFIG_HOME");
    const auto oldData = qgetenv("XDG_DATA_HOME");
    const auto oldDesktop = qgetenv("XDG_CURRENT_DESKTOP");
    const auto oldPath = qgetenv("PATH");
    const auto cleanup = qScopeGuard([&] {
      for (const auto& pair : QList<QPair<const char*, QByteArray>>{
             {"XDG_CONFIG_HOME", oldConfig}, {"XDG_DATA_HOME", oldData}, {"XDG_CURRENT_DESKTOP", oldDesktop}, {"PATH", oldPath}})
        pair.second.isNull() ? qunsetenv(pair.first) : qputenv(pair.first, pair.second);
    });
    qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
    qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
    qputenv("XDG_CURRENT_DESKTOP", "");
    qputenv("PATH", QCoreApplication::applicationDirPath().toUtf8() + ":" + oldPath);
    QVERIFY(QDir().mkpath(dir.filePath("data/applications")));
    QVERIFY(QDir().mkpath(dir.filePath("config")));
    const QString desktop = "io.github.tsouth89.omaroll.desktop";
    QVERIFY(QFile::copy(QFINDTESTDATA("../packaging/io.github.tsouth89.omaroll.desktop"),
                       dir.filePath("data/applications/") + desktop));
    QFile other(dir.filePath("data/applications/other.desktop"));
    QVERIFY(other.open(QIODevice::WriteOnly));
    other.write("[Desktop Entry]\nType=Application\nName=Other\nExec=/usr/bin/true %f\nMimeType=image/png;application/pdf;\n");
    other.close();
    const auto writeDefaults = [&](const QByteArray& contents) {
      QFile f(dir.filePath("config/mimeapps.list"));
      return f.open(QIODevice::WriteOnly) && f.write(contents) == contents.size();
    };
    QVERIFY(writeDefaults("[Default Applications]\nimage/png=other.desktop;\napplication/pdf=other.desktop;\ninode/directory=other.desktop;\n"));
    MimeDefaults defaults;
    const QString report = defaults.apply(false, "images");
    QVERIFY2(defaults.succeeded(), qPrintable(report));
    QVERIFY2(report.contains("image/png: other.desktop -> " + desktop), qPrintable(report));
    // Repeating the command must retain the original replaced handler.
    defaults.apply(false, "images");
    QVERIFY(defaults.succeeded());
    const QString restored = defaults.apply(true, "images");
    QVERIFY2(defaults.succeeded(), qPrintable(restored));
    QVERIFY(restored.contains("image/png: restored other.desktop"));
    // A handler chosen after an earlier --set-default is the one put back.
    defaults.apply(false, "images");
    QVERIFY(defaults.succeeded());
    QFile third(dir.filePath("data/applications/third.desktop"));
    QVERIFY(third.open(QIODevice::WriteOnly));
    third.write("[Desktop Entry]\nType=Application\nName=Third\nExec=/usr/bin/true %f\nMimeType=image/png;\n");
    third.close();
    QVERIFY(writeDefaults("[Default Applications]\nimage/png=third.desktop;\napplication/pdf=other.desktop;\ninode/directory=other.desktop;\n"));
    defaults.apply(false, "images");
    QVERIFY(defaults.succeeded());
    const QString newer = defaults.apply(true, "images");
    QVERIFY2(newer.contains("image/png: restored third.desktop"), qPrintable(newer));
    QVERIFY(writeDefaults("[Default Applications]\nimage/png=other.desktop;\napplication/pdf=other.desktop;\ninode/directory=other.desktop;\n"));
    QFile config(dir.filePath("config/mimeapps.list"));
    QVERIFY(config.open(QIODevice::ReadOnly));
    auto contents = config.readAll(); config.close();
    QVERIFY(contents.contains("inode/directory=other.desktop;"));
    QVERIFY(contents.contains("application/pdf=other.desktop;"));
    // No saved record: remove only Omaroll, including Added Associations.
    QVERIFY(writeDefaults("[Default Applications]\nimage/png=io.github.tsouth89.omaroll.desktop;other.desktop;\n[Added Associations]\nimage/png=io.github.tsouth89.omaroll.desktop;other.desktop;\n"));
    defaults.apply(true, "images");
    QVERIFY(defaults.succeeded());
    QVERIFY(config.open(QIODevice::ReadOnly));
    contents = config.readAll();
    QVERIFY(!contents.contains(desktop.toUtf8()));
    QVERIFY(contents.contains("image/png=other.desktop;"));
    const auto all = MimeDefaults::types(dir.filePath("data/applications/") + desktop, "all");
    QVERIFY(!all.contains("inode/directory"));
    QVERIFY(!all.contains("application/pdf"));
    QVERIFY(all.contains("image/png"));
    QVERIFY(all.contains("video/mp4"));
    QVERIFY(MimeDefaults::types(dir.filePath("data/applications/") + desktop, "bad").isEmpty());

    // Settings and the empty library make the same change on a worker, and
    // say what changed.
    QSignalSpy finished(&defaults, &MimeDefaults::finished);
    defaults.applyAsync(false, "images");
    QVERIFY(defaults.busy());
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 30000);
    QVERIFY2(finished.first().at(0).toBool(), qPrintable(finished.first().at(2).toString()));
    QVERIFY2(finished.first().at(1).toString().startsWith("Omaroll now opens"),
             qPrintable(finished.first().at(1).toString()));
    // Worded for the group asked for: pictures only.
    QVERIFY2(finished.first().at(1).toString().contains("of picture"),
             qPrintable(finished.first().at(1).toString()));
    QVERIFY2(!finished.first().at(1).toString().contains("video"),
             qPrintable(finished.first().at(1).toString()));
    QTRY_VERIFY_WITH_TIMEOUT(defaults.known() && !defaults.busy(), 10000);
    QVERIFY(defaults.imagesDefault());

    // A check asked for while one runs is not lost: the running one read the
    // state from before the change, and a second one follows it.
    defaults.refresh();
    QThreadPool::globalInstance()->waitForDone();
    QVERIFY(other.open(QIODevice::WriteOnly));
    other.write("[Desktop Entry]\nType=Application\nName=Other\nExec=/usr/bin/true %f\nMimeType=image/png;image/jpeg;\n");
    other.close();
    QVERIFY(writeDefaults("[Default Applications]\nimage/jpeg=other.desktop;\n"));
    defaults.refresh();
    QTRY_VERIFY_WITH_TIMEOUT(!defaults.busy(), 10000);
    QVERIFY(!defaults.imagesDefault());
  }

  void mimeDefaultsTextEditsDeleteRatherThanBlank() {
    const QString desktop = QStringLiteral("io.github.tsouth89.omaroll.desktop");
    const QString text = QStringLiteral(
        "# mine\n[Default Applications]\nimage/png=%1\nimage/gif=%1;imv.desktop;\n\n"
        "[Added Associations]\nimage/png=%1;other.desktop;\nimage/jpeg=%1;\n").arg(desktop);
    QCOMPARE(MimeDefaults::defaultLine(text, "image/png"), "image/png=" + desktop);
    QCOMPARE(MimeDefaults::defaultLine(text, "image/jpeg"), QString());
    QCOMPARE(MimeDefaults::withoutOmaroll(text, "image/png"),
             QStringLiteral("# mine\n[Default Applications]\nimage/gif=%1;imv.desktop;\n\n"
                            "[Added Associations]\nimage/png=other.desktop;\nimage/jpeg=%1;\n")
                 .arg(desktop));
    // The replaced line comes back exactly, punctuation and all.
    QCOMPARE(MimeDefaults::withoutOmaroll(text, "image/png", "image/png=imv.desktop;"),
             QStringLiteral("# mine\n[Default Applications]\nimage/png=imv.desktop;\n"
                            "image/gif=%1;imv.desktop;\n\n"
                            "[Added Associations]\nimage/png=other.desktop;\nimage/jpeg=%1;\n")
                 .arg(desktop));
    QCOMPARE(MimeDefaults::withoutOmaroll(text, "image/gif"),
             QStringLiteral("# mine\n[Default Applications]\nimage/png=%1\nimage/gif=imv.desktop;\n\n"
                            "[Added Associations]\nimage/png=%1;other.desktop;\nimage/jpeg=%1;\n")
                 .arg(desktop));
    QCOMPARE(MimeDefaults::withoutOmaroll(text, "video/mp4"), text);
    // A saved line that lists Omaroll behind another app comes back without it.
    bool restored = false;
    QCOMPARE(MimeDefaults::withoutOmaroll(text, "image/png",
                                          "image/png=imv.desktop;" + desktop + ";", &restored),
             QStringLiteral("# mine\n[Default Applications]\nimage/png=imv.desktop;\n"
                            "image/gif=%1;imv.desktop;\n\n"
                            "[Added Associations]\nimage/png=other.desktop;\nimage/jpeg=%1;\n")
                 .arg(desktop));
    QVERIFY(restored);
    MimeDefaults::withoutOmaroll(text, "image/gif", "image/gif=imv.desktop;", &restored);
    QVERIFY(!restored);
    // A line an earlier unset already put back counts as restored.
    const QString back = MimeDefaults::withoutOmaroll(text, "image/png", "image/png=imv.desktop;");
    QCOMPARE(MimeDefaults::withoutOmaroll(back, "image/png", "image/png=imv.desktop;", &restored),
             back);
    QVERIFY(restored);
    // The user's exclusions stay: they keep Omaroll out of lists below.
    const QString removed = QStringLiteral(
        "[Removed Associations]\nimage/png=%1;\n[Added Associations]\nimage/png=%1;\n").arg(desktop);
    QCOMPARE(MimeDefaults::withoutOmaroll(removed, "image/png"),
             QStringLiteral("[Removed Associations]\nimage/png=%1;\n[Added Associations]\n").arg(desktop));
    // Its header is read as xdg-mime reads headers, by how the line starts.
    const QString commented = QStringLiteral("[Removed Associations] # mine\nimage/png=%1;\n").arg(desktop);
    QCOMPARE(MimeDefaults::withoutOmaroll(commented, "image/png"), commented);
    // CRLF lists: Omaroll is found without a trailing semicolon, and the
    // lines that stay keep their carriage returns.
    const QString crlf = QStringLiteral(
        "[Default Applications]\r\nimage/png=%1\r\nimage/gif=%1;imv.desktop;\r\n").arg(desktop);
    QCOMPARE(MimeDefaults::withoutOmaroll(crlf, "image/png"),
             QStringLiteral("[Default Applications]\r\nimage/gif=%1;imv.desktop;\r\n").arg(desktop));
    QCOMPARE(MimeDefaults::withoutOmaroll(crlf, "image/gif"),
             QStringLiteral("[Default Applications]\r\nimage/png=%1\r\nimage/gif=imv.desktop;\r\n")
                 .arg(desktop));
  }

  void mimeDefaultsCyclesLeaveTheFileAsItWas() {
    QTemporaryDir dir;
    const auto oldConfig = qgetenv("XDG_CONFIG_HOME");
    const auto oldData = qgetenv("XDG_DATA_HOME");
    const auto oldDesktop = qgetenv("XDG_CURRENT_DESKTOP");
    const auto oldPath = qgetenv("PATH");
    const auto cleanup = qScopeGuard([&] {
      for (const auto& pair : QList<QPair<const char*, QByteArray>>{
             {"XDG_CONFIG_HOME", oldConfig}, {"XDG_DATA_HOME", oldData}, {"XDG_CURRENT_DESKTOP", oldDesktop}, {"PATH", oldPath}})
        pair.second.isNull() ? qunsetenv(pair.first) : qputenv(pair.first, pair.second);
    });
    qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
    qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
    qputenv("XDG_CURRENT_DESKTOP", "");
    // xdg-utils 1.2.1 skips a default whose Exec is not on PATH.
    qputenv("PATH", QCoreApplication::applicationDirPath().toUtf8() + ":" + oldPath);
    QVERIFY(QDir().mkpath(dir.filePath("data/applications")));
    QVERIFY(QDir().mkpath(dir.filePath("config")));
    QVERIFY(QFile::copy(QFINDTESTDATA("../packaging/io.github.tsouth89.omaroll.desktop"),
                        dir.filePath("data/applications/io.github.tsouth89.omaroll.desktop")));
    for (const auto& [name, types] : QList<QPair<QString, QByteArray>>{
           {"imv", "image/png;image/jpeg;"}, {"mpv", "video/mp4;video/webm;video/x-matroska;"}}) {
      QFile app(dir.filePath("data/applications/" + name + ".desktop"));
      QVERIFY(app.open(QIODevice::WriteOnly));
      app.write("[Desktop Entry]\nType=Application\nName=" + name.toUtf8() +
                "\nExec=/usr/bin/true %f\nMimeType=" + types + "\n");
    }
    // Comments, blank lines, other groups, a trailing semicolon on one line
    // and not another, and types the user has no line for at all.
    const QByteArray original =
        "# my defaults\n[Default Applications]\ntext/plain=nvim.desktop\n"
        "video/mp4=mpv.desktop;\nimage/png=imv.desktop\n\nvideo/webm=mpv.desktop\n\n"
        "[Added Associations]\nvideo/mp4=mpv.desktop;\n";
    QFile list(dir.filePath("config/mimeapps.list"));
    QVERIFY(list.open(QIODevice::WriteOnly));
    QCOMPARE(list.write(original), original.size());
    list.close();
    // Videos alone: xdg-mime takes about a second per type here.
    MimeDefaults defaults;
    for (int cycle = 1; cycle <= 3; ++cycle) {
      const QString set = defaults.apply(false, "videos");
      QVERIFY2(defaults.succeeded(), qPrintable(set));
      QVERIFY2(set.contains("video/mp4: mpv.desktop -> io.github.tsouth89.omaroll.desktop"),
               qPrintable(set));
      const QString unset = defaults.apply(true, "videos");
      QVERIFY2(defaults.succeeded(), qPrintable(unset));
      QVERIFY2(unset.contains("video/mp4: restored mpv.desktop"), qPrintable(unset));
      QVERIFY2(unset.contains("video/webm: restored mpv.desktop"), qPrintable(unset));
      QVERIFY(list.open(QIODevice::ReadOnly));
      const QByteArray after = list.readAll();
      list.close();
      QVERIFY2(after == original, qPrintable(QStringLiteral("cycle %1:\n%2")
                                                 .arg(cycle).arg(QString::fromUtf8(after))));
    }
  }

  void mimeDefaultsUndoWhatXdgMimeAddedAroundOmaroll() {
    // A list without the section: xdg-mime appended a blank line and the header.
    QCOMPARE(MimeDefaults::withoutAddedStructure(
                 "[Added Associations]\na=b;\n\n[Default Applications]\n", false, true),
             QStringLiteral("[Added Associations]\na=b;\n"));
    QCOMPARE(MimeDefaults::withoutAddedStructure("a=b\n\n[Default Applications]\n\n", false, true),
             QStringLiteral("a=b\n\n"));
    QCOMPARE(MimeDefaults::withoutAddedStructure("\n[Default Applications]\n", false, true),
             QString());
    // A section that holds something else now stays.
    QCOMPARE(MimeDefaults::withoutAddedStructure("\n[Default Applications]\nx=y\n", false, true),
             QStringLiteral("\n[Default Applications]\nx=y\n"));
    // One that was there before is never taken out.
    QCOMPARE(MimeDefaults::withoutAddedStructure("\n[Default Applications]\n", true, true),
             QStringLiteral("\n[Default Applications]\n"));
    // And the final newline goes from a list that ended without one.
    QCOMPARE(MimeDefaults::withoutAddedStructure("[Default Applications]\nx=y;\n", true, false),
             QStringLiteral("[Default Applications]\nx=y;"));
  }

  // Each starting state of the user's list, three set and unset cycles each,
  // ends byte for byte where it began (or absent, if it was absent).
  void mimeDefaultsCyclesRestoreEveryStartingFile_data() {
    QTest::addColumn<bool>("exists");
    QTest::addColumn<QByteArray>("original");
    QTest::newRow("no file") << false << QByteArray();
    QTest::newRow("empty file") << true << QByteArray();
    QTest::newRow("no defaults section")
        << true << QByteArray("# mine\n[Added Associations]\ntext/plain=nvim.desktop;\n");
    // The first app listed is gone and a later one answers. The whole line
    // comes back, not just the app that answered.
    QTest::newRow("no final newline")
        << true << QByteArray("[Default Applications]\napplication/pdf=gone.desktop;evince.desktop;");
    // xdg-mime adds its line to the first defaults section, so the user's
    // line in a later one stays and is not put back a second time.
    QTest::newRow("second defaults section")
        << true << QByteArray("[Default Applications]\ntext/plain=nvim.desktop\n[Added Associations]\n"
                              "text/plain=nvim.desktop;\n[Default Applications]\napplication/pdf=evince.desktop\n");
    // xdg-mime takes any line starting with the header as the section.
    QTest::newRow("header with a comment")
        << true << QByteArray("[Default Applications] # mine\napplication/pdf=evince.desktop;\n");
  }

  // A list that is not UTF-8 could not be written back byte for byte, so
  // --set-default leaves it alone and says so.
  void mimeDefaultsLeaveAListThatIsNotUtf8Alone() {
    QTemporaryDir dir;
    const auto oldConfig = qgetenv("XDG_CONFIG_HOME");
    const auto oldData = qgetenv("XDG_DATA_HOME");
    const auto oldDesktop = qgetenv("XDG_CURRENT_DESKTOP");
    const auto cleanup = qScopeGuard([&] {
      for (const auto& pair : QList<QPair<const char*, QByteArray>>{
             {"XDG_CONFIG_HOME", oldConfig}, {"XDG_DATA_HOME", oldData}, {"XDG_CURRENT_DESKTOP", oldDesktop}})
        pair.second.isNull() ? qunsetenv(pair.first) : qputenv(pair.first, pair.second);
    });
    qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
    qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
    qputenv("XDG_CURRENT_DESKTOP", "");
    QVERIFY(QDir().mkpath(dir.filePath("data/applications")));
    QVERIFY(QDir().mkpath(dir.filePath("config")));
    QVERIFY(QFile::copy(QFINDTESTDATA("../packaging/io.github.tsouth89.omaroll.desktop"),
                        dir.filePath("data/applications/io.github.tsouth89.omaroll.desktop")));
    QFile evince(dir.filePath("data/applications/evince.desktop"));
    QVERIFY(evince.open(QIODevice::WriteOnly));
    evince.write("[Desktop Entry]\nType=Application\nName=Evince\nExec=/usr/bin/true %f\n"
                "MimeType=application/pdf;\n");
    evince.close();
    QFile list(dir.filePath("config/mimeapps.list"));
    const QString why = list.fileName() + " is not valid UTF-8 or starts with a byte-order mark, "
                                          "so Omaroll leaves it unchanged";
    const auto write = [&list](const QByteArray& bytes) {
      QVERIFY(list.open(QIODevice::WriteOnly));
      QCOMPARE(list.write(bytes), bytes.size());
      list.close();
    };
    const auto contents = [&list] {
      list.open(QIODevice::ReadOnly);
      const QByteArray bytes = list.readAll();
      list.close();
      return bytes;
    };
    MimeDefaults defaults;
    for (const QByteArray& original : {QByteArray("# caf\xe9\n[Default Applications]\napplication/pdf=evince.desktop\n"),
                                       QByteArray("\xEF\xBB\xBF[Default Applications]\napplication/pdf=evince.desktop\n")}) {
      write(original);
      const QString set = defaults.apply(false, "pdf");
      QVERIFY(!defaults.succeeded());
      QVERIFY2(set.contains("Could not set application/pdf (" + why + ")"), qPrintable(set));
      QVERIFY2(MimeDefaults::summarize(false, set, false, "pdf").contains(why), qPrintable(set));
      QCOMPARE(contents(), original);
    }
    // Unset says the same about a list that names Omaroll.
    const QByteArray named = "# caf\xe9\n[Default Applications]\napplication/pdf=io.github.tsouth89.omaroll.desktop\n";
    write(named);
    const QString unset = defaults.apply(true, "pdf");
    QVERIFY(!defaults.succeeded());
    QVERIFY2(unset.contains("Could not unset application/pdf (" + why + ")"), qPrintable(unset));
    QVERIFY2(MimeDefaults::summarize(true, unset, false, "pdf").contains("could not be changed: " + why),
             qPrintable(unset));
    QCOMPARE(contents(), named);
  }

  void mimeDefaultsCyclesRestoreEveryStartingFile() {
    QFETCH(bool, exists);
    QFETCH(QByteArray, original);
    QTemporaryDir dir;
    const auto oldConfig = qgetenv("XDG_CONFIG_HOME");
    const auto oldData = qgetenv("XDG_DATA_HOME");
    const auto oldDesktop = qgetenv("XDG_CURRENT_DESKTOP");
    const auto oldPath = qgetenv("PATH");
    const auto cleanup = qScopeGuard([&] {
      for (const auto& pair : QList<QPair<const char*, QByteArray>>{
             {"XDG_CONFIG_HOME", oldConfig}, {"XDG_DATA_HOME", oldData}, {"XDG_CURRENT_DESKTOP", oldDesktop}, {"PATH", oldPath}})
        pair.second.isNull() ? qunsetenv(pair.first) : qputenv(pair.first, pair.second);
    });
    qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
    qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
    qputenv("XDG_CURRENT_DESKTOP", "");
    qputenv("PATH", QCoreApplication::applicationDirPath().toUtf8() + ":" + oldPath);
    QVERIFY(QDir().mkpath(dir.filePath("data/applications")));
    QVERIFY(QDir().mkpath(dir.filePath("config")));
    QVERIFY(QFile::copy(QFINDTESTDATA("../packaging/io.github.tsouth89.omaroll.desktop"),
                        dir.filePath("data/applications/io.github.tsouth89.omaroll.desktop")));
    // xdg-utils 1.2.1 picks among desktop files in name order when no list
    // says: evince before io.github.tsouth89.omaroll.
    QFile evince(dir.filePath("data/applications/evince.desktop"));
    QVERIFY(evince.open(QIODevice::WriteOnly));
    evince.write("[Desktop Entry]\nType=Application\nName=Evince\nExec=/usr/bin/true %f\n"
                "MimeType=application/pdf;\n");
    evince.close();
    QFile list(dir.filePath("config/mimeapps.list"));
    if (exists) {
      QVERIFY(list.open(QIODevice::WriteOnly));
      QCOMPARE(list.write(original), original.size());
      list.close();
    }
    MimeDefaults defaults;
    for (int cycle = 1; cycle <= 3; ++cycle) {
      const QString set = defaults.apply(false, "pdf");
      QVERIFY2(defaults.succeeded(), qPrintable(set));
      QVERIFY2(set.contains("-> io.github.tsouth89.omaroll.desktop"), qPrintable(set));
      const QString unset = defaults.apply(true, "pdf");
      QVERIFY2(defaults.succeeded(), qPrintable(unset));
      QCOMPARE(list.exists(), exists);
      if (!exists) continue;
      QVERIFY(list.open(QIODevice::ReadOnly));
      const QByteArray after = list.readAll();
      list.close();
      QVERIFY2(after == original, qPrintable(QStringLiteral("cycle %1:\n%2")
                                                 .arg(cycle).arg(QString::fromUtf8(after))));
    }
  }

  // Another app chosen after --set-default through a list that ranks higher
  // (here hyprland-mimeapps.list) still gets the user's own line back.
  void mimeDefaultsRestoreTheLineWhenAnotherListNowAnswers() {
    QTemporaryDir dir;
    const auto oldConfig = qgetenv("XDG_CONFIG_HOME");
    const auto oldData = qgetenv("XDG_DATA_HOME");
    const auto oldDesktop = qgetenv("XDG_CURRENT_DESKTOP");
    const auto oldPath = qgetenv("PATH");
    const auto cleanup = qScopeGuard([&] {
      for (const auto& pair : QList<QPair<const char*, QByteArray>>{
             {"XDG_CONFIG_HOME", oldConfig}, {"XDG_DATA_HOME", oldData}, {"XDG_CURRENT_DESKTOP", oldDesktop}, {"PATH", oldPath}})
        pair.second.isNull() ? qunsetenv(pair.first) : qputenv(pair.first, pair.second);
    });
    qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
    qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
    qputenv("XDG_CURRENT_DESKTOP", "Hyprland");
    qputenv("PATH", QCoreApplication::applicationDirPath().toUtf8() + ":" + oldPath);
    QVERIFY(QDir().mkpath(dir.filePath("data/applications")));
    QVERIFY(QDir().mkpath(dir.filePath("config")));
    QVERIFY(QFile::copy(QFINDTESTDATA("../packaging/io.github.tsouth89.omaroll.desktop"),
                        dir.filePath("data/applications/io.github.tsouth89.omaroll.desktop")));
    for (const QString name : {QStringLiteral("evince"), QStringLiteral("other")}) {
      QFile app(dir.filePath("data/applications/" + name + ".desktop"));
      QVERIFY(app.open(QIODevice::WriteOnly));
      app.write("[Desktop Entry]\nType=Application\nName=" + name.toUtf8() +
                "\nExec=/usr/bin/true %f\nMimeType=application/pdf;\n");
    }
    const QByteArray original = "[Default Applications]\napplication/pdf=gone.desktop;evince.desktop;\n";
    QFile list(dir.filePath("config/mimeapps.list"));
    QVERIFY(list.open(QIODevice::WriteOnly));
    QCOMPARE(list.write(original), original.size());
    list.close();
    MimeDefaults defaults;
    const QString set = defaults.apply(false, "pdf");
    QVERIFY2(set.contains("application/pdf: evince.desktop -> io.github.tsouth89.omaroll.desktop"),
             qPrintable(set));
    QFile chosen(dir.filePath("config/hyprland-mimeapps.list"));
    QVERIFY(chosen.open(QIODevice::WriteOnly));
    chosen.write("[Default Applications]\napplication/pdf=other.desktop;\n");
    chosen.close();
    const QString unset = defaults.apply(true, "pdf");
    QVERIFY2(defaults.succeeded(), qPrintable(unset));
    QVERIFY2(unset.contains("application/pdf: kept other.desktop"), qPrintable(unset));
    QVERIFY(list.open(QIODevice::ReadOnly));
    QCOMPARE(list.readAll(), original);
    list.close();
    QVERIFY(chosen.remove());

    // The app the user listed first is installed after --set-default: the
    // restored line answers with it, and is not rewritten to the app that
    // answered before.
    QVERIFY(defaults.apply(false, "pdf").contains("-> io.github.tsouth89.omaroll.desktop"));
    QFile gone(dir.filePath("data/applications/gone.desktop"));
    QVERIFY(gone.open(QIODevice::WriteOnly));
    gone.write("[Desktop Entry]\nType=Application\nName=Gone\nExec=/usr/bin/true %f\n"
               "MimeType=application/pdf;\n");
    gone.close();
    const QString back = defaults.apply(true, "pdf");
    QVERIFY2(defaults.succeeded(), qPrintable(back));
    QVERIFY(list.open(QIODevice::ReadOnly));
    QCOMPARE(list.readAll(), original);
    list.close();

    // A list that cannot be read is left alone, and the restore can be tried
    // again once it can. (Root reads it anyway, so that part needs a user.)
    QVERIFY(defaults.apply(false, "pdf").contains("-> io.github.tsouth89.omaroll.desktop"));
    QVERIFY(list.open(QIODevice::ReadOnly));
    const QByteArray whileSet = list.readAll();
    list.close();
    QFile::Permissions permissions = list.permissions();
    QVERIFY(list.setPermissions(QFileDevice::Permissions()));
    if (!list.open(QIODevice::ReadOnly)) {
      const QString refused = defaults.apply(true, "pdf");
      QVERIFY2(!defaults.succeeded(), qPrintable(refused));
      QVERIFY(list.setPermissions(permissions));
      QVERIFY(list.open(QIODevice::ReadOnly));
      QCOMPARE(list.readAll(), whileSet);
      list.close();
    } else {
      list.close();
      QVERIFY(list.setPermissions(permissions));
    }
    const QString retried = defaults.apply(true, "pdf");
    QVERIFY2(defaults.succeeded(), qPrintable(retried));
    QVERIFY(list.open(QIODevice::ReadOnly));
    QCOMPARE(list.readAll(), original);
  }

  // A second --set-default, made while another app answers through a list
  // that ranks higher, must not save Omaroll's own line over the user's line
  // saved by the first, or --unset-default would delete that line for good.
  void mimeDefaultsKeepTheSavedLineAcrossARepeatedSet() {
    QTemporaryDir dir;
    const auto oldConfig = qgetenv("XDG_CONFIG_HOME");
    const auto oldData = qgetenv("XDG_DATA_HOME");
    const auto oldDesktop = qgetenv("XDG_CURRENT_DESKTOP");
    const auto oldPath = qgetenv("PATH");
    const auto cleanup = qScopeGuard([&] {
      for (const auto& pair : QList<QPair<const char*, QByteArray>>{
             {"XDG_CONFIG_HOME", oldConfig}, {"XDG_DATA_HOME", oldData}, {"XDG_CURRENT_DESKTOP", oldDesktop}, {"PATH", oldPath}})
        pair.second.isNull() ? qunsetenv(pair.first) : qputenv(pair.first, pair.second);
    });
    qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
    qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
    qputenv("XDG_CURRENT_DESKTOP", "Hyprland");
    qputenv("PATH", QCoreApplication::applicationDirPath().toUtf8() + ":" + oldPath);
    QVERIFY(QDir().mkpath(dir.filePath("data/applications")));
    QVERIFY(QDir().mkpath(dir.filePath("config")));
    QVERIFY(QFile::copy(QFINDTESTDATA("../packaging/io.github.tsouth89.omaroll.desktop"),
                        dir.filePath("data/applications/io.github.tsouth89.omaroll.desktop")));
    for (const QString name : {QStringLiteral("evince"), QStringLiteral("other")}) {
      QFile app(dir.filePath("data/applications/" + name + ".desktop"));
      QVERIFY(app.open(QIODevice::WriteOnly));
      app.write("[Desktop Entry]\nType=Application\nName=" + name.toUtf8() +
                "\nExec=/usr/bin/true %f\nMimeType=application/pdf;\n");
    }
    const QByteArray original = "[Default Applications]\napplication/pdf=evince.desktop;\n";
    QFile list(dir.filePath("config/mimeapps.list"));
    QVERIFY(list.open(QIODevice::WriteOnly));
    QCOMPARE(list.write(original), original.size());
    list.close();
    MimeDefaults defaults;
    const QString first = defaults.apply(false, "pdf");
    QVERIFY2(first.contains("application/pdf: evince.desktop -> io.github.tsouth89.omaroll.desktop"),
             qPrintable(first));
    QFile chosen(dir.filePath("config/hyprland-mimeapps.list"));
    QVERIFY(chosen.open(QIODevice::WriteOnly));
    chosen.write("[Default Applications]\napplication/pdf=other.desktop;\n");
    chosen.close();
    const QString second = defaults.apply(false, "pdf");
    QVERIFY2(second.contains("application/pdf: other.desktop -> io.github.tsouth89.omaroll.desktop"),
             qPrintable(second));
    const QString unset = defaults.apply(true, "pdf");
    QVERIFY2(defaults.succeeded(), qPrintable(unset));
    QVERIFY(list.open(QIODevice::ReadOnly));
    QCOMPARE(list.readAll(), original);
  }

  // An unset that put the user's line back but failed on another list is
  // tried again. The retry must leave that line as it is, even when the app
  // it now answers with is not the one recorded, and not write the recorded
  // app over it.
  void mimeDefaultsRetryKeepsTheLineAlreadyRestored() {
    QTemporaryDir dir;
    const auto oldConfig = qgetenv("XDG_CONFIG_HOME");
    const auto oldData = qgetenv("XDG_DATA_HOME");
    const auto oldDesktop = qgetenv("XDG_CURRENT_DESKTOP");
    const auto oldPath = qgetenv("PATH");
    const auto cleanup = qScopeGuard([&] {
      for (const auto& pair : QList<QPair<const char*, QByteArray>>{
             {"XDG_CONFIG_HOME", oldConfig}, {"XDG_DATA_HOME", oldData}, {"XDG_CURRENT_DESKTOP", oldDesktop}, {"PATH", oldPath}})
        pair.second.isNull() ? qunsetenv(pair.first) : qputenv(pair.first, pair.second);
    });
    qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
    qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
    qputenv("XDG_CURRENT_DESKTOP", "Hyprland");
    qputenv("PATH", QCoreApplication::applicationDirPath().toUtf8() + ":" + oldPath);
    QVERIFY(QDir().mkpath(dir.filePath("data/applications")));
    QVERIFY(QDir().mkpath(dir.filePath("config")));
    const QString desktop = QStringLiteral("io.github.tsouth89.omaroll.desktop");
    QVERIFY(QFile::copy(QFINDTESTDATA("../packaging/io.github.tsouth89.omaroll.desktop"),
                        dir.filePath("data/applications/" + desktop)));
    const auto install = [&](const QString& name) {
      QFile app(dir.filePath("data/applications/" + name + ".desktop"));
      QVERIFY(app.open(QIODevice::WriteOnly));
      app.write("[Desktop Entry]\nType=Application\nName=" + name.toUtf8() +
                "\nExec=/usr/bin/true %f\nMimeType=application/pdf;\n");
    };
    install(QStringLiteral("evince"));
    const QByteArray original = "[Default Applications]\napplication/pdf=gone.desktop;evince.desktop;\n";
    QFile list(dir.filePath("config/mimeapps.list"));
    QVERIFY(list.open(QIODevice::WriteOnly));
    QCOMPARE(list.write(original), original.size());
    list.close();
    MimeDefaults defaults;
    const QString set = defaults.apply(false, "pdf");
    QVERIFY2(set.contains("application/pdf: evince.desktop -> " + desktop), qPrintable(set));

    // A desktop list also names Omaroll, and cannot be read for now.
    QFile other(dir.filePath("config/hyprland-mimeapps.list"));
    QVERIFY(other.open(QIODevice::WriteOnly));
    other.write("[Default Applications]\napplication/pdf=" + desktop.toUtf8() + ";\n");
    other.close();
    const QFile::Permissions permissions = other.permissions();
    QVERIFY(other.setPermissions(QFileDevice::Permissions()));
    if (other.open(QIODevice::ReadOnly)) {
      other.close();
      QVERIFY(other.setPermissions(permissions));
      QSKIP("Unreadable files can be read here (root)");
    }
    const QString partial = defaults.apply(true, "pdf");
    QVERIFY2(!defaults.succeeded(), qPrintable(partial));
    QVERIFY(list.open(QIODevice::ReadOnly));
    QCOMPARE(list.readAll(), original);
    list.close();

    // The user's first app is installed meanwhile, so the restored line now
    // answers ahead of the recorded evince.
    install(QStringLiteral("gone"));
    QVERIFY(other.setPermissions(permissions));
    const QString retried = defaults.apply(true, "pdf");
    QVERIFY2(defaults.succeeded(), qPrintable(retried));
    QVERIFY(list.open(QIODevice::ReadOnly));
    QCOMPARE(list.readAll(), original);
    list.close();
    QVERIFY(other.open(QIODevice::ReadOnly));
    QCOMPARE(other.readAll(), QByteArray("[Default Applications]\n"));
  }

  void defaultViewerChangesAreSummarized() {
    const QString set = QStringLiteral(
        "image/png: other.desktop -> io.github.tsouth89.omaroll.desktop\n"
        "image/jpeg: imv.desktop -> io.github.tsouth89.omaroll.desktop\n"
        "video/mp4: mpv.desktop -> io.github.tsouth89.omaroll.desktop\n"
        "image/gif: (none) -> io.github.tsouth89.omaroll.desktop\n"
        "image/webp: already Omaroll");
    QCOMPARE(MimeDefaults::summarize(false, set, true),
             QStringLiteral("Omaroll now opens 4 types of picture and video, replacing other, imv and mpv."));
    QCOMPARE(MimeDefaults::summarize(false, QStringLiteral("image/png: already Omaroll"), true),
             QStringLiteral("Omaroll already opens your pictures and videos."));
    QCOMPARE(MimeDefaults::summarize(false, set + QStringLiteral("\nCould not set image/bmp"), false),
             QStringLiteral("Omaroll now opens 4 types of picture and video, replacing other, imv and mpv. "
                            "1 type could not be changed."));
    const QString unset = QStringLiteral(
        "image/png: restored org.gnome.Loupe.desktop\nvideo/mp4: restored mpv.desktop\n"
        "image/gif: removed Omaroll\nimage/bmp: kept other.desktop\n"
        "image/x-tga: removed your setting; it still opens with Omaroll "
        "(a system default, or no other app handles it)");
    QCOMPARE(MimeDefaults::summarize(true, unset, true),
             QStringLiteral("Restored Loupe and mpv for 3 types. 1 other type keeps its system default."));
    QCOMPARE(MimeDefaults::summarize(true, QStringLiteral("image/png: kept other.desktop"), true),
             QStringLiteral("Nothing to restore. Omaroll was not the default."));
    // A setting removed while Omaroll stays the default is not "nothing".
    const QString stays = QStringLiteral(
        "image/png: removed your setting; it still opens with Omaroll (a system default, or no "
        "other app handles it)");
    QCOMPARE(MimeDefaults::summarize(true, stays, true),
             QStringLiteral("1 type keeps its system default."));
    QCOMPARE(MimeDefaults::summarize(true, QStringLiteral("image/gif: restored imv.desktop\n") + stays +
                                               QStringLiteral("\nimage/jpeg: removed your setting; "
                                                              "it still opens with Omaroll (x)"),
                                     true),
             QStringLiteral("Restored imv for 1 type. 2 other types keep their system default."));
    // Many untouched types after a real restore read as kept, not as a failed undo.
    QString many = QStringLiteral("image/gif: restored imv.desktop");
    for (int i = 0; i < 36; ++i)
      many += QStringLiteral("\nimage/x-%1: removed your setting; it still opens with Omaroll (x)").arg(i);
    QCOMPARE(MimeDefaults::summarize(true, many, true),
             QStringLiteral("Restored imv for 1 type. 36 other types keep their system default."));
    QCOMPARE(MimeDefaults::summarize(true, many.section(u'\n', 1), true),
             QStringLiteral("36 types keep their system default."));
    // Worded for the group that was asked for.
    const QString pdf = QStringLiteral(
        "application/pdf: org.gnome.Papers.desktop -> io.github.tsouth89.omaroll.desktop");
    QCOMPARE(MimeDefaults::summarize(false, pdf, true, QStringLiteral("pdf")),
             QStringLiteral("Omaroll now opens 1 type of PDF, replacing Papers."));
    QCOMPARE(MimeDefaults::summarize(false, QStringLiteral("application/pdf: already Omaroll"), true,
                                     QStringLiteral("pdf")),
             QStringLiteral("Omaroll already opens your PDFs."));
    QCOMPARE(MimeDefaults::summarize(false, QStringLiteral("video/mp4: already Omaroll"), true,
                                     QStringLiteral("videos")),
             QStringLiteral("Omaroll already opens your videos."));
  }

  void diagnosticsNameVersionsGraphicsAndMissingTools() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto make = [&](const QString& relative, const QByteArray& contents = {}) {
      const QString path = root.filePath(relative);
      QDir().mkpath(QFileInfo(path).path());
      QFile file(path);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write(contents);
    };
    // pacman's local database: one directory per installed package.
    for (const char* entry : {"omarchy-dev-4.0.0.r7620.gd9cc361-1", "hyprland-0.57.1-2",
                              "hyprland-guiutils-0.2.2-6", "omarchy-keyring-20251027-1"}) {
      QVERIFY(QDir().mkpath(root.filePath(QStringLiteral("local/") + QLatin1String(entry))));
    }
    // A sysfs drm tree: an adapter with its connectors, bound to amdgpu.
    make(QStringLiteral("sys/devices/gpu0/vendor"), "0x1002\n");
    make(QStringLiteral("sys/devices/gpu0/device"), "0x744c\n");
    QVERIFY(QDir().mkpath(root.filePath(QStringLiteral("sys/drivers/amdgpu"))));
    QVERIFY(QFile::link(root.filePath(QStringLiteral("sys/drivers/amdgpu")),
                        root.filePath(QStringLiteral("sys/devices/gpu0/driver"))));
    QVERIFY(QDir().mkpath(root.filePath(QStringLiteral("drm/card0"))));
    QVERIFY(QDir().mkpath(root.filePath(QStringLiteral("drm/card0-DP-1"))));
    QVERIFY(QFile::link(root.filePath(QStringLiteral("sys/devices/gpu0")),
                        root.filePath(QStringLiteral("drm/card0/device"))));
    make(QStringLiteral("module/amdgpu/version"), "6.1.2\n");
    make(QStringLiteral("state/omarchy/current/theme.name"), "catppuccin-latte\n");

    Diagnostics::Sources sources;
    sources.pacmanLocal = root.filePath(QStringLiteral("local"));
    sources.omarchyPath = QStringLiteral("/usr/share/omarchy");
    sources.drm = root.filePath(QStringLiteral("drm"));
    sources.modules = root.filePath(QStringLiteral("module"));
    make(QStringLiteral("dri/renderD128"), "");
    make(QStringLiteral("va/radeonsi_drv_video.so"), "");
    make(QStringLiteral("va/nvidia_drv_video.so"), "");
    make(QStringLiteral("va/libva.so"), "");
    sources.dri = root.filePath(QStringLiteral("dri"));
    sources.vaDrivers = {root.filePath(QStringLiteral("va")), root.filePath(QStringLiteral("none"))};
    sources.stateHome = root.filePath(QStringLiteral("state"));
    sources.configHome = root.filePath(QStringLiteral("config"));
    const QStringList installed = {QStringLiteral("ffmpeg"), QStringLiteral("ffprobe"),
                                   QStringLiteral("pdftoppm"), QStringLiteral("pdftotext"),
                                   QStringLiteral("wl-copy"), QStringLiteral("rawtherapee")};
    sources.hasProgram = [&](const QString& program) { return installed.contains(program); };

    QCOMPARE(Diagnostics::packageVersion(sources.pacmanLocal, QStringLiteral("hyprland")),
             QStringLiteral("0.57.1-2"));
    QCOMPARE(Diagnostics::packageVersion(sources.pacmanLocal, QStringLiteral("omarchy")), QString());
    QCOMPARE(Diagnostics::themeName(sources), QStringLiteral("Catppuccin Latte"));
    {
      // A leftover state name without a theme beside it loses to the config
      // root the app reads its colours from.
      QTemporaryDir split;
      const auto put = [&](const QString& relative, const QByteArray& contents) {
        QDir().mkpath(QFileInfo(split.filePath(relative)).path());
        QFile file(split.filePath(relative));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(contents);
      };
      put(QStringLiteral("state/omarchy/current/theme.name"), "old-theme\n");
      put(QStringLiteral("config/omarchy/current/theme.name"), "tokyo-night\n");
      put(QStringLiteral("config/omarchy/current/theme/colors.toml"), "background = \"#000000\"\n");
      Diagnostics::Sources moved = sources;
      moved.stateHome = split.filePath(QStringLiteral("state"));
      moved.configHome = split.filePath(QStringLiteral("config"));
      QCOMPARE(Diagnostics::themeName(moved), QStringLiteral("Tokyo Night"));
    }

    const QString report = Diagnostics::report(sources, QStringLiteral("wayland"),
                                               QStringLiteral("Catppuccin Latte"), 1.5);
    const QStringList lines = report.split(u'\n');
    QVERIFY2(lines.contains(QStringLiteral("Omarchy: 4.0.0.r7620.gd9cc361-1 (omarchy-dev)")), qPrintable(report));
    QVERIFY2(lines.contains(QStringLiteral("Hyprland: 0.57.1-2")), qPrintable(report));
    QVERIFY2(lines.contains(QStringLiteral("GPU: AMD (1002:744c), driver amdgpu 6.1.2")), qPrintable(report));
    QCOMPARE(lines.filter(QStringLiteral("GPU: ")).size(), 1);
    QVERIFY2(lines.contains(QStringLiteral("VA-API: nvidia, radeonsi (installed; decoding not probed)")), qPrintable(report));
    {
      Diagnostics::Sources noDriver = sources;
      noDriver.vaDrivers = {root.filePath(QStringLiteral("none"))};
      QCOMPARE(Diagnostics::vaapi(noDriver), QStringLiteral("not available (no VA driver installed)"));
      noDriver.dri = root.filePath(QStringLiteral("none"));
      QCOMPARE(Diagnostics::vaapi(noDriver), QStringLiteral("not available (no GPU render node)"));
    }
    QVERIFY(lines.contains(QStringLiteral("Theme: Catppuccin Latte")));
    QVERIFY(lines.contains(QStringLiteral("Scale factor: 1.5")));
    QVERIFY(lines.contains(QStringLiteral("tesseract: missing")));
    QVERIFY(lines.contains(QStringLiteral("ffmpeg: present")));
    QVERIFY(!report.contains(root.path()));

    // One row per package with what it enables; any RAW editor will do, and
    // Omarchy's own helpers are not something to pacman -S.
    QStringList packages;
    for (const QVariant& row : Diagnostics::missing(sources)) {
      const QVariantMap map = row.toMap();
      packages << map.value(QStringLiteral("package")).toString();
      QCOMPARE(map.value(QStringLiteral("install")).toString(),
               QStringLiteral("sudo pacman -S ") + packages.last());
      QVERIFY(!map.value(QStringLiteral("feature")).toString().isEmpty());
    }
    QVERIFY2(packages.contains(QStringLiteral("tesseract tesseract-data-eng")), qPrintable(packages.join(u',')));
    QVERIFY(packages.contains(QStringLiteral("imagemagick")));
    QVERIFY(packages.contains(QStringLiteral("libjpeg-turbo")));
    QVERIFY(!packages.contains(QStringLiteral("ffmpeg")));
    QVERIFY(!packages.contains(QStringLiteral("poppler")));
    QVERIFY(!packages.contains(QStringLiteral("darktable")));
    QVERIFY(!packages.contains(QStringLiteral("omarchy")));
    QCOMPARE(packages.removeDuplicates(), 0);
    // One suggestion each for Annotate and the full-size view, and none once
    // either tool of a pair is there.
    QVERIFY(packages.contains(QStringLiteral("omasnap")));
    QVERIFY(!packages.contains(QStringLiteral("tensaku")));
    {
      QTemporaryDir omarchy;
      QVERIFY(omarchy.isValid());
      Diagnostics::Sources viewers = sources;
      viewers.omarchyPath = omarchy.path();
      const auto suggested = [&] {
        QStringList names;
        for (const QVariant& row : Diagnostics::missing(viewers)) {
          names << row.toMap().value(QStringLiteral("package")).toString();
        }
        return names;
      };
      QVERIFY(suggested().contains(QStringLiteral("imv")));
      QVERIFY(!suggested().contains(QStringLiteral("omaview")));
      QVERIFY(QDir().mkpath(omarchy.filePath(QStringLiteral("default/applications"))));
      QFile defaults(omarchy.filePath(QStringLiteral("default/applications/mimeapps.list")));
      QVERIFY(defaults.open(QIODevice::WriteOnly));
      defaults.write("[Default Applications]\nimage/png=omaview.desktop\n");
      defaults.close();
      QVERIFY(suggested().contains(QStringLiteral("omaview")));
      QVERIFY(!suggested().contains(QStringLiteral("imv")));
      const QStringList withOld = installed + QStringList{QStringLiteral("imv"), QStringLiteral("tensaku")};
      viewers.hasProgram = [&](const QString& program) { return withOld.contains(program); };
      for (const QString& name : {QStringLiteral("omaview"), QStringLiteral("imv"), QStringLiteral("omasnap"),
                                  QStringLiteral("tensaku")}) {
        QVERIFY2(!suggested().contains(name), qPrintable(name));
      }
    }

    // Tesseract without the language data Omaroll asks it for names the
    // package that has it.
    {
      QTemporaryDir tessdata;
      QFile german(tessdata.filePath(QStringLiteral("deu.traineddata")));
      QVERIFY(german.open(QIODevice::WriteOnly));
      german.close();
      const QStringList withTesseract = installed + QStringList{QStringLiteral("tesseract")};
      Diagnostics::Sources ocr = sources;
      ocr.hasProgram = [&](const QString& program) { return withTesseract.contains(program); };
      ocr.tessdata = {tessdata.path()};
      ocr.ocrLanguages = QStringLiteral("eng+deu+../x");
      const auto ocrPackages = [&] {
        QStringList names;
        for (const QVariant& row : Diagnostics::missing(ocr)) {
          const QVariantMap map = row.toMap();
          const QString package = map.value(QStringLiteral("package")).toString();
          // The install command, so a mismatch shows up in the checks below.
          names << (map.value(QStringLiteral("install")).toString() == u"sudo pacman -S " + package
                        ? package
                        : QStringLiteral("bad install: ") + package);
        }
        return names;
      };
      QStringList names = ocrPackages();
      QVERIFY2(names.contains(QStringLiteral("tesseract-data-eng")), qPrintable(names.join(u',')));
      QVERIFY(!names.contains(QStringLiteral("tesseract-data-deu")));
      QVERIFY(!names.contains(QStringLiteral("tesseract tesseract-data-eng")));
      QVERIFY(names.filter(QStringLiteral("..")).isEmpty());
      QVERIFY(names.filter(QStringLiteral("bad install")).isEmpty());
      QFile english(tessdata.filePath(QStringLiteral("eng.traineddata")));
      QVERIFY(english.open(QIODevice::WriteOnly));
      english.close();
      names = ocrPackages();
      QVERIFY(names.filter(QStringLiteral("tesseract")).isEmpty());
    }

    // Without tesseract, its install brings the configured languages.
    {
      QTemporaryDir tessdata;
      Diagnostics::Sources ocr = sources;
      ocr.tessdata = {tessdata.path()};
      const auto tesseractRow = [&] {
        for (const QVariant& row : Diagnostics::missing(ocr)) {
          const QVariantMap map = row.toMap();
          if (map.value(QStringLiteral("program")).toString() == u"tesseract") {
            return map.value(QStringLiteral("install")).toString();
          }
        }
        return QString();
      };
      ocr.ocrLanguages = QStringLiteral("deu");
      QCOMPARE(tesseractRow(), QStringLiteral("sudo pacman -S tesseract tesseract-data-deu"));
      ocr.ocrLanguages = QStringLiteral("eng+deu+../x");
      QCOMPARE(tesseractRow(), QStringLiteral("sudo pacman -S tesseract tesseract-data-eng tesseract-data-deu"));
    }

    // TESSDATA_PREFIX set to the folder above the data: tesseract finds
    // nothing there, so say how to fix the prefix instead of what to install.
    {
      QTemporaryDir prefix;
      QVERIFY(QDir().mkpath(prefix.filePath(QStringLiteral("tessdata"))));
      QFile english(prefix.filePath(QStringLiteral("tessdata/eng.traineddata")));
      QVERIFY(english.open(QIODevice::WriteOnly));
      english.close();
      const QStringList withTesseract = installed + QStringList{QStringLiteral("tesseract")};
      Diagnostics::Sources ocr = sources;
      ocr.hasProgram = [&](const QString& program) { return withTesseract.contains(program); };
      ocr.tessdata = {prefix.path()};
      ocr.tessdataBelowPrefix = prefix.filePath(QStringLiteral("tessdata"));
      QStringList installs;
      for (const QVariant& row : Diagnostics::missing(ocr)) {
        installs << row.toMap().value(QStringLiteral("install")).toString();
      }
      QVERIFY2(installs.filter(QStringLiteral("tesseract-data")).isEmpty(), qPrintable(installs.join(u',')));
      QVERIFY2(installs.contains(QStringLiteral(
                   "Set TESSDATA_PREFIX to its tessdata folder, which has the language data")),
               qPrintable(installs.join(u',')));
      QVERIFY(!installs.join(u',').contains(prefix.path()));
      // With the prefix right, nothing is left to say.
      ocr.tessdata = {ocr.tessdataBelowPrefix};
      installs.clear();
      for (const QVariant& row : Diagnostics::missing(ocr)) {
        installs << row.toMap().value(QStringLiteral("install")).toString();
      }
      QVERIFY(installs.filter(QStringLiteral("TESSDATA_PREFIX")).isEmpty());
    }

    // Nothing to find: say so rather than guess.
    Diagnostics::Sources empty;
    empty.pacmanLocal = root.filePath(QStringLiteral("none"));
    empty.omarchyPath = root.filePath(QStringLiteral("none"));
    empty.drm = root.filePath(QStringLiteral("none"));
    const QStringList bare =
        Diagnostics::report(empty, QStringLiteral("none (command line)"), QString(), 0).split(u'\n');
    QVERIFY(bare.contains(QStringLiteral("Omarchy: development checkout")));
    // No pacman database: absent from it says nothing.
    QVERIFY(bare.contains(QStringLiteral("Hyprland: unknown")));
    QVERIFY(bare.filter(QStringLiteral("Hyprland config")).isEmpty());
    QVERIFY(bare.contains(QStringLiteral("GPU: not found")));
    QCOMPARE(bare.filter(QStringLiteral("VA-API: ")).size(), 1);
    QVERIFY(bare.filter(QStringLiteral("Scale factor")).isEmpty());
    QVERIFY(bare.contains(QStringLiteral("darktable: missing")));
    // Which optional image formats have a plugin, from what Qt loaded.
    const QStringList plugins = bare.filter(QStringLiteral("Image plugins: "));
    QCOMPARE(plugins.size(), 1);
    QCOMPARE(plugins.first().contains(QStringLiteral("WebP")),
             QImageReader::supportedImageFormats().contains("webp"));
    empty.omarchyPath.clear();
    QVERIFY(Diagnostics::missing(empty).size() > 10);
    QCOMPARE(Diagnostics::themeName(empty), QStringLiteral("not found"));
  }

  void diagnosticsAskHyprctlWhenPacmanCannotSay() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const QString sleep = QStandardPaths::findExecutable(QStringLiteral("sleep"));
    QVERIFY(!sleep.isEmpty());
    const QString bin = root.filePath(QStringLiteral("bin"));
    QVERIFY(QDir().mkpath(bin));
    // A stand-in hyprctl on PATH, run by the real runner. It logs each call.
    const auto fakeHyprctl = [&](const QByteArray& body) {
      QFile script(bin + QStringLiteral("/hyprctl"));
      QVERIFY(script.open(QIODevice::WriteOnly | QIODevice::Truncate));
      script.write("#!/bin/sh\necho \"$*\" >> '" + root.filePath(QStringLiteral("calls")).toUtf8() +
                   "'\n" + body);
      script.close();
      script.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    };
    const auto calls = [&] {
      QFile log(root.filePath(QStringLiteral("calls")));
      return log.open(QIODevice::ReadOnly) ? QString::fromUtf8(log.readAll()).trimmed() : QString();
    };
    const QByteArray previousPath = qgetenv("PATH");
    const QByteArray previousSignature = qgetenv("HYPRLAND_INSTANCE_SIGNATURE");
    const auto restore = qScopeGuard([&] {
      qputenv("PATH", previousPath);
      previousSignature.isNull() ? qunsetenv("HYPRLAND_INSTANCE_SIGNATURE")
                                 : qputenv("HYPRLAND_INSTANCE_SIGNATURE", previousSignature);
    });
    qputenv("PATH", bin.toUtf8());
    qputenv("HYPRLAND_INSTANCE_SIGNATURE", "test");

    // A container without pacman's database, as a bug reporter's may be.
    QVERIFY(QDir().mkpath(root.filePath(QStringLiteral("share"))));
    {
      QFile version(root.filePath(QStringLiteral("share/version")));
      QVERIFY(version.open(QIODevice::WriteOnly));
      version.write("4.0.0.alpha\n");
    }
    Diagnostics::Sources sources = Diagnostics::Sources::system();
    QVERIFY(sources.hyprlandRunning);
    sources.pacmanLocal = root.filePath(QStringLiteral("none"));
    sources.omarchyPath.clear();
    sources.omarchyInstalled = root.filePath(QStringLiteral("share"));
    const auto report = [&] {
      return Diagnostics::report(sources, QStringLiteral("none (command line)"), QString(), 0).split(u'\n');
    };

    fakeHyprctl("case \"$*\" in\n"
                "  '-j version') printf '{\"version\":\"0.57.1\",\"tag\":\"v0.57.1\"}' ;;\n"
                "  '-j status') printf '{\"configProvider\":\"lua\",\"backend\":\"wayland\"}' ;;\n"
                "  *) exit 1 ;;\n"
                "esac\n");
    QStringList lines = report();
    QVERIFY2(lines.contains(QStringLiteral("Hyprland: 0.57.1 (from hyprctl)")), qPrintable(lines.join(u'\n')));
    QVERIFY2(lines.contains(QStringLiteral("Hyprland config: lua (hyprland.lua)")), qPrintable(lines.join(u'\n')));
    QVERIFY2(lines.contains(QStringLiteral("Omarchy: unknown (version file says 4.0.0.alpha)")),
             qPrintable(lines.join(u'\n')));
    QVERIFY(lines.filter(QStringLiteral("Session: ")).first().endsWith(u", Hyprland running"));
    QVERIFY(!lines.join(u'\n').contains(root.path()));

    // An older hyprctl with only a tag, and no status request.
    fakeHyprctl("case \"$*\" in\n"
                "  '-j version') printf '{\"tag\":\"v0.48.0\"}' ;;\n"
                "  *) echo unknown request ;;\n"
                "esac\n");
    lines = report();
    QVERIFY2(lines.contains(QStringLiteral("Hyprland: 0.48.0 (from hyprctl)")), qPrintable(lines.join(u'\n')));
    QVERIFY2(lines.contains(QStringLiteral("Hyprland config: unknown")), qPrintable(lines.join(u'\n')));

    // Failing, then hanging: unknown, not "not installed" or empty.
    fakeHyprctl("echo 'Could not connect to Hyprland' >&2\nexit 1\n");
    lines = report();
    QVERIFY2(lines.contains(QStringLiteral("Hyprland: unknown")), qPrintable(lines.join(u'\n')));
    QVERIFY(lines.contains(QStringLiteral("Hyprland config: unknown")));
    fakeHyprctl("exec '" + sleep.toUtf8() + "' 5\n");
    QElapsedTimer timer;
    timer.start();
    QCOMPARE(Diagnostics::hyprlandVersion(sources), QStringLiteral("unknown"));
    QVERIFY2(timer.elapsed() < 4000, qPrintable(QString::number(timer.elapsed())));
    {
      // Copy diagnostics in Settings: the window keeps running while a hung
      // hyprctl is waited out, and a second click meanwhile is ignored.
      AppSettings settings;
      QSignalSpy copied(&settings, &AppSettings::diagnosticsCopied);
      QGuiApplication::clipboard()->setText(QStringLiteral("before"));
      timer.restart();
      settings.copyDiagnostics(QStringLiteral("Catppuccin Latte"), 1);
      settings.copyDiagnostics(QStringLiteral("Catppuccin Latte"), 1);
      QVERIFY2(timer.elapsed() < 250, qPrintable(QString::number(timer.elapsed())));
      QCOMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("before"));
      QVERIFY(copied.wait(5000));
      const QString text = QGuiApplication::clipboard()->text();
      QVERIFY2(text.contains(QStringLiteral("\nHyprland config: unknown\n")), qPrintable(text));
      QVERIFY(text.contains(QStringLiteral("\nTheme: Catppuccin Latte\n")));
      QTest::qWait(100);
      QCOMPARE(copied.size(), 1);
    }

    // A pacman package wins, and hyprctl is not asked for the version.
    QVERIFY(QDir().mkpath(root.filePath(QStringLiteral("local/hyprland-0.57.1-2"))));
    QVERIFY(QDir().mkpath(root.filePath(QStringLiteral("local/omarchy-3.2.0-1"))));
    sources.pacmanLocal = root.filePath(QStringLiteral("local"));
    QFile::remove(root.filePath(QStringLiteral("calls")));
    QCOMPARE(Diagnostics::hyprlandVersion(sources), QStringLiteral("0.57.1-2"));
    QCOMPARE(Diagnostics::omarchyVersion(sources), QStringLiteral("3.2.0-1 (omarchy)"));
    QCOMPARE(calls(), QString());

    // Not running: hyprctl is never run. A database without Hyprland means
    // it isn't installed; no database means nobody can say.
    sources.hyprlandRunning = false;
    QVERIFY(QDir(root.filePath(QStringLiteral("local/hyprland-0.57.1-2"))).removeRecursively());
    lines = report();
    QVERIFY2(lines.contains(QStringLiteral("Hyprland: not installed")), qPrintable(lines.join(u'\n')));
    QVERIFY(lines.filter(QStringLiteral("Hyprland config")).isEmpty());
    sources.pacmanLocal = root.filePath(QStringLiteral("none"));
    QCOMPARE(Diagnostics::hyprlandVersion(sources), QStringLiteral("unknown"));
    QCOMPARE(calls(), QString());

    // Running, but hyprctl isn't installed.
    sources.hyprlandRunning = true;
    QVERIFY(QFile::remove(bin + QStringLiteral("/hyprctl")));
    QCOMPARE(Diagnostics::hyprlandVersion(sources), QStringLiteral("unknown"));
    QCOMPARE(Diagnostics::hyprlandConfig(sources), QStringLiteral("unknown"));
  }

  void windowRulesOfferStaysDismissed() {
    QTemporaryDir profile;
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, profile.path());
    const auto restore = qScopeGuard([&] {
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath("config"));
    });
    {
      AppSettings settings;
      QVERIFY(!settings.windowRulesOfferDismissed());
      settings.dismissWindowRulesOffer();
      QVERIFY(settings.windowRulesOfferDismissed());
    }
    {
      AppSettings settings;
      QVERIFY(settings.windowRulesOfferDismissed());
    }
    // Installation also ends the offer permanently, including after removal.
    QSettings state(QSettings::IniFormat, QSettings::UserScope, "omaroll", "omaroll");
    state.remove(AppSettings::kWindowRulesOfferDismissedKey);
    state.sync();
    const QString hypr = profile.filePath("hypr");
    QVERIFY(QDir().mkpath(hypr));
    QFile config(hypr + "/hyprland.lua");
    QVERIFY(config.open(QIODevice::WriteOnly));
    config.write("require(\"default.hypr.omarchy\")\n");
    config.close();
    AppSettings settings;
    settings.setHyprDirectory(hypr);
    QVERIFY(!settings.windowRulesOfferDismissed());
    settings.installWindowRules();
    QCOMPARE(settings.windowRules(), QStringLiteral("installed"));
    QVERIFY(settings.windowRulesOfferDismissed());
    settings.removeWindowRules();
    QCOMPARE(settings.windowRules(), QStringLiteral("available"));
    QVERIFY(settings.windowRulesOfferDismissed());
  }

  void windowRulesInstallAndRemoveCleanly() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const QString hypr = root.filePath(QStringLiteral("hypr"));
    QVERIFY(QDir().mkpath(hypr));
    const QString config = hypr + QStringLiteral("/hyprland.lua");
    const QString rules = hypr + QStringLiteral("/omaroll.lua");
    const auto read = [](const QString& path) {
      QFile file(path);
      return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    };
    const auto write = [](const QString& path, const QByteArray& bytes) {
      QFile file(path);
      QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
      file.write(bytes);
    };

    // No config, or one that isn't Omarchy's: nothing is written.
    QCOMPARE(HyprlandSetup::rulesState(hypr), HyprlandSetup::RulesState::Unsupported);
    QVERIFY(!HyprlandSetup::installRules(hypr).ok);
    write(config, "monitor = ,preferred,auto,1\n");
    QCOMPARE(HyprlandSetup::rulesState(hypr), HyprlandSetup::RulesState::Unsupported);
    QVERIFY(!HyprlandSetup::installRules(hypr).ok);
    QVERIFY(!QFile::exists(rules));
    // Omarchy's import commented out loads none of its helpers.
    write(config, "-- require(\"default.hypr.omarchy\")\n--[[ require(\"default.hypr.omarchy\") ]]\n");
    QCOMPARE(HyprlandSetup::rulesState(hypr), HyprlandSetup::RulesState::Unsupported);
    QVERIFY(!HyprlandSetup::installRules(hypr).ok);
    QVERIFY(!QFile::exists(rules));

    // A block comment left open swallows anything added after it, so install
    // refuses instead of claiming rules that never load (found by fuzz_hyprland).
    const QByteArray open = "dofile(\"bootstrap.lua\")\nrequire(\"default.hypr.omarchy\")\n--[[\nold stuff\n";
    write(config, open);
    auto refused = HyprlandSetup::installRules(hypr);
    QVERIFY(!refused.ok);
    QVERIFY2(refused.message.contains(QStringLiteral("never closed")), qPrintable(refused.message));
    QCOMPARE(read(config), open);
    QVERIFY(!QFile::exists(rules));
    // A string continued with \z may hold "--[[" without opening a comment.
    const QByteArray continued = "dofile(\"bootstrap.lua\")\nrequire(\"default.hypr.omarchy\")\n"
                                 "local note = \"keep \\z\n   --[[ this ]] is text\"\n";
    write(config, continued);
    auto zEscape = HyprlandSetup::installRules(hypr);
    QVERIFY2(zEscape.ok, qPrintable(zEscape.message));
    QCOMPARE(HyprlandSetup::rulesState(hypr), HyprlandSetup::RulesState::Installed);
    QVERIFY(HyprlandSetup::removeRules(hypr).ok);
    QCOMPARE(read(config), continued);
    QFile::remove(rules);
    // The same string may carry "return" onto its last line without ending the
    // file with one. A block placed before that line would sit inside the
    // string and turn the rest of the line into a comment (found by
    // fuzz_hyprland), so the block goes at the end.
    for (const QByteArray& carriedReturn :
         {QByteArray("local note = \"keep \\z\nreturn -- \" require(\"default.hypr.omarchy\")\n"),
          QByteArray("local note = \"keep \\\nreturn -- \" require(\"default.hypr.omarchy\")\n"),
          QByteArray("local note = \"keep \\\r\nreturn -- \" require(\"default.hypr.omarchy\")\r\n")}) {
      write(config, carriedReturn);
      auto carried = HyprlandSetup::installRules(hypr);
      QVERIFY2(carried.ok, qPrintable(carried.message));
      QCOMPARE(HyprlandSetup::rulesState(hypr), HyprlandSetup::RulesState::Installed);
      QVERIFY(read(config).startsWith(carriedReturn));
      QVERIFY(HyprlandSetup::removeRules(hypr).ok);
      QCOMPARE(read(config), carriedReturn);
      QFile::remove(rules);
    }
    // A require carried inside such a string loads nothing, so install still
    // adds its own.
    const QByteArray quotedRequire = "require(\"default.hypr.omarchy\")\nlocal note = \"keep \\z\n"
                                     "require('hypr.omaroll') \"\n";
    write(config, quotedRequire);
    QVERIFY(HyprlandSetup::installRules(hypr).ok);
    QCOMPARE(HyprlandSetup::rulesState(hypr), HyprlandSetup::RulesState::Installed);
    QVERIFY(read(config).size() > quotedRequire.size());
    QVERIFY(HyprlandSetup::removeRules(hypr).ok);
    QCOMPARE(read(config), quotedRequire);
    QFile::remove(rules);

    const QByteArray original ="dofile(\"bootstrap.lua\")\nrequire(\"default.hypr.omarchy\")\nrequire(\"hypr.bindings\")\n";
    write(config, original);
    QCOMPARE(HyprlandSetup::rulesState(hypr), HyprlandSetup::RulesState::NotInstalled);
    const QByteArray bundled = HyprlandSetup::bundledRules();
    // Pictures stay opaque under Omarchy's Glassy look, and the opt-out tag
    // Omarchy no longer has is gone.
    QVERIFY(bundled.contains("opacity = \"1 1\""));
    QVERIFY(bundled.contains("float = true"));
    QVERIFY(!bundled.contains("default-opacity"));

    auto result = HyprlandSetup::installRules(hypr);
    QVERIFY2(result.ok, qPrintable(result.message));
    QCOMPARE(HyprlandSetup::rulesState(hypr), HyprlandSetup::RulesState::Installed);
    QVERIFY(read(rules).startsWith("-- Installed by Omaroll."));
    QVERIFY(read(rules).endsWith(bundled));
    QVERIFY(read(config).startsWith(original));
    QCOMPARE(read(config).count("require(\"hypr.omaroll\")"), 1);
    // Optional, so a deleted rules file can't break the whole config, and
    // without Omarchy's require_optional, which older Omarchy lacks.
    QVERIFY(read(config).contains(
        "if package.searchpath(\"hypr.omaroll\", package.path) then require(\"hypr.omaroll\") end"));
    QVERIFY(!read(config).contains("require_optional"));

    // Twice is once.
    result = HyprlandSetup::installRules(hypr);
    QVERIFY(result.ok);
    QVERIFY(result.message.contains(QStringLiteral("already")));
    QCOMPARE(read(config).count("require(\"hypr.omaroll\")"), 1);

    // A deleted rules file shows as not installed, and installing writes it
    // back without a second require.
    QVERIFY(QFile::remove(rules));
    QCOMPARE(HyprlandSetup::rulesState(hypr), HyprlandSetup::RulesState::NotInstalled);
    result = HyprlandSetup::installRules(hypr);
    QVERIFY(result.ok);
    QVERIFY2(result.message.contains(QStringLiteral("restored")), qPrintable(result.message));
    QVERIFY(read(rules).endsWith(bundled));
    QCOMPARE(read(config).count("require(\"hypr.omaroll\")"), 1);
    QCOMPARE(HyprlandSetup::rulesState(hypr), HyprlandSetup::RulesState::Installed);

    // A config that can't be read stops removal before the rules file goes.
    {
      QTemporaryDir other;
      QVERIFY(QDir().mkpath(other.filePath(QStringLiteral("hyprland.lua"))));
      QVERIFY(QFile::copy(rules, other.filePath(QStringLiteral("omaroll.lua"))));
      const auto blocked = HyprlandSetup::removeRules(other.path());
      QVERIFY(!blocked.ok);
      QVERIFY2(blocked.message.contains(QStringLiteral("Could not read")), qPrintable(blocked.message));
      QVERIFY(QFile::exists(other.filePath(QStringLiteral("omaroll.lua"))));
    }

    result = HyprlandSetup::removeRules(hypr);
    QVERIFY(result.ok);
    QCOMPARE(read(config), original);
    QVERIFY(!QFile::exists(rules));
    QCOMPARE(HyprlandSetup::rulesState(hypr), HyprlandSetup::RulesState::NotInstalled);
    QVERIFY(HyprlandSetup::removeRules(hypr).message.contains(QStringLiteral("not installed")));

    // A copy made by hand, required the way the README used to say, is
    // recognized; the user's own file is never replaced or deleted.
    const QByteArray theirs = "-- my rules\no.window(\"x\", { opacity = \"1 1\" })\n";
    write(rules, theirs);
    write(config, original + "require(\"hypr.omaroll\")\n");
    QCOMPARE(HyprlandSetup::rulesState(hypr), HyprlandSetup::RulesState::Installed);
    result = HyprlandSetup::installRules(hypr);
    QVERIFY(result.message.contains(QStringLiteral("kept")));
    QCOMPARE(read(rules), theirs);
    result = HyprlandSetup::removeRules(hypr);
    QVERIFY(result.message.contains(QStringLiteral("kept")));
    QCOMPARE(read(rules), theirs);
    QCOMPARE(read(config), original);

    // A symlinked config, as dotfile managers make, stays a symlink.
    QVERIFY(QFile::remove(rules));
    const QString target = root.filePath(QStringLiteral("dotfiles-hyprland.lua"));
    QVERIFY(QFile::rename(config, target));
    QVERIFY(QFile::link(target, config));
    QVERIFY(HyprlandSetup::installRules(hypr).ok);
    QVERIFY(QFileInfo(config).isSymLink());
    QVERIFY(read(target).contains("hypr.omaroll"));
    QVERIFY(HyprlandSetup::removeRules(hypr).ok);
    QCOMPARE(read(target), original);
  }

  void windowRulesRestoreHyprlandLuaByteForByte() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const QString hypr = root.filePath(QStringLiteral("hypr"));
    QVERIFY(QDir().mkpath(hypr));
    const QString config = hypr + QStringLiteral("/hyprland.lua");
    const QString rules = hypr + QStringLiteral("/omaroll.lua");
    const auto read = [](const QString& path) {
      QFile file(path);
      return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    };
    const auto write = [](const QString& path, const QByteArray& bytes) {
      QFile file(path);
      QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
      file.write(bytes);
    };
    const QByteArray omarchy = "require(\"default.hypr.omarchy\")";

    // Install then remove gives back exactly the bytes that were there.
    const QList<QPair<const char*, QByteArray>> cases = {
        {"no trailing newline", omarchy},
        {"not UTF-8", "-- caf\xe9\n" + omarchy + "\n"},
        {"BOM", "\xEF\xBB\xBF" + omarchy + "\n"},
        {"CRLF", omarchy + "\r\n-- mine\r\n"},
        {"CRLF, no trailing newline", omarchy + "\r\n-- mine"},
        {"trailing blank lines", omarchy + "\n\n\n"},
        {"a mention in a comment", omarchy + "\nrequire(\"hypr.bindings\") -- see \"hypr.omaroll\"\n"},
        {"a block-commented require",
         omarchy + "\n--[[\nrequire(\"hypr.omaroll\")\n]]\n--[==[ require('hypr.omaroll') ]==]\n"},
    };
    for (const auto& [name, original] : cases) {
      write(config, original);
      QVERIFY2(HyprlandSetup::rulesState(hypr) == HyprlandSetup::RulesState::NotInstalled, name);
      auto result = HyprlandSetup::installRules(hypr);
      QVERIFY2(result.ok, qPrintable(QLatin1String(name) + u": " + result.message));
      QVERIFY2(read(config).startsWith(original), name);
      QVERIFY2(read(config).contains("then require(\"hypr.omaroll\") end"), name);
      QVERIFY2(HyprlandSetup::rulesState(hypr) == HyprlandSetup::RulesState::Installed, name);
      if (QByteArray(name).startsWith("CRLF")) {
        QVERIFY2(!read(config).mid(original.size()).replace("\r\n", "").contains('\n'), name);
      }
      result = HyprlandSetup::removeRules(hypr);
      QVERIFY2(result.ok, qPrintable(QLatin1String(name) + u": " + result.message));
      QCOMPARE(read(config).toHex(), original.toHex());
      QVERIFY2(!QFile::exists(rules), name);
    }

    // Lines written after an install that ended the last line stay on their
    // own line.
    write(config, omarchy);
    QVERIFY(HyprlandSetup::installRules(hypr).ok);
    write(config, read(config) + "require(\"hypr.later\")\n");
    QVERIFY(HyprlandSetup::removeRules(hypr).ok);
    QCOMPARE(read(config), omarchy + "\nrequire(\"hypr.later\")\n");

    // A line that loads the rules among other things is the user's: install
    // sees the rules as loaded, and removal reports the line instead of
    // dropping hypr.mine with it. The rules file stays, since a plain require
    // of a missing module would break the config; until it is there the
    // rules count as not installed, and install only writes the file.
    const QByteArray combined = omarchy + "\nrequire(\"hypr.omaroll\"); require(\"hypr.mine\")\n";
    write(config, combined);
    QCOMPARE(HyprlandSetup::rulesState(hypr), HyprlandSetup::RulesState::NotInstalled);
    auto result = HyprlandSetup::installRules(hypr);
    QVERIFY2(result.message.contains(QStringLiteral("restored")), qPrintable(result.message));
    QCOMPARE(read(config), combined);
    QVERIFY(QFile::exists(rules));
    QCOMPARE(HyprlandSetup::rulesState(hypr), HyprlandSetup::RulesState::Installed);
    result = HyprlandSetup::removeRules(hypr);
    QVERIFY(result.ok);
    QVERIFY2(result.message.contains(QStringLiteral("Line 2 ")), qPrintable(result.message));
    QCOMPARE(read(config), combined);
    QVERIFY(QFile::exists(rules));
    QVERIFY(QFile::remove(rules));

    // An editor save between Omaroll's read and write wins; nothing is
    // overwritten and a rules file written just now goes again.
    write(config, omarchy + "\n");
    HyprlandSetup::beforeConfigWrite = [&] {
      write(config, omarchy + "\n-- saved meanwhile\n");
    };
    result = HyprlandSetup::installRules(hypr);
    HyprlandSetup::beforeConfigWrite = nullptr;
    QVERIFY(!result.ok);
    QVERIFY2(result.message.contains(QStringLiteral("changed")), qPrintable(result.message));
    QCOMPARE(read(config), omarchy + "\n-- saved meanwhile\n");
    QVERIFY(!QFile::exists(rules));
    QVERIFY(HyprlandSetup::installRules(hypr).ok);
    HyprlandSetup::beforeConfigWrite = [&] { write(config, read(config) + "-- again\n"); };
    result = HyprlandSetup::removeRules(hypr);
    HyprlandSetup::beforeConfigWrite = nullptr;
    QVERIFY(!result.ok);
    QVERIFY(read(config).endsWith("-- again\n"));
    QVERIFY(QFile::exists(rules));
    QVERIFY(HyprlandSetup::removeRules(hypr).ok);
    QCOMPARE(read(config), omarchy + "\n-- saved meanwhile\n-- again\n");

    // hyprland.lua that can't be replaced: install fails and leaves no
    // omaroll.lua behind.
    const QString locked = root.filePath(QStringLiteral("locked"));
    QVERIFY(QDir().mkpath(locked));
    const QString target = locked + QStringLiteral("/hyprland.lua");
    write(target, omarchy + "\n");
    QVERIFY(QFile::remove(config));
    QVERIFY(QFile::link(target, config));
    QVERIFY(QFile::setPermissions(locked, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
    const auto unlock = qScopeGuard([&] {
      QFile::setPermissions(locked, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    });
    if (QFile probe(locked + QStringLiteral("/probe")); probe.open(QIODevice::WriteOnly)) {
      QSKIP("running with permission to write a read-only directory");
    }
    result = HyprlandSetup::installRules(hypr);
    QVERIFY(!result.ok);
    QVERIFY(!QFile::exists(rules));
    QCOMPARE(read(target), omarchy + "\n");
  }

  void windowRulesKeepTheConfigValid() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const QString hypr = root.filePath(QStringLiteral("hypr"));
    QVERIFY(QDir().mkpath(hypr));
    const QString config = hypr + QStringLiteral("/hyprland.lua");
    const QString rules = hypr + QStringLiteral("/omaroll.lua");
    const auto read = [](const QString& path) {
      QFile file(path);
      return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    };
    const auto write = [](const QString& path, const QByteArray& bytes) {
      QFile file(path);
      QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
      file.write(bytes);
    };
    QString lua = QStandardPaths::findExecutable(QStringLiteral("lua5.4"));
    if (lua.isEmpty()) lua = QStandardPaths::findExecutable(QStringLiteral("lua"));
    // Runs a chunk with $FILE and $DIR set; true when it ran without error.
    const auto runLua = [&](const QByteArray& chunk, const QString& file) {
      QProcess process;
      QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
      environment.insert(QStringLiteral("FILE"), file);
      environment.insert(QStringLiteral("DIR"), root.path());
      process.setProcessEnvironment(environment);
      process.start(lua, {QStringLiteral("-e"), QString::fromUtf8(chunk)});
      return process.waitForFinished(10000) && process.exitStatus() == QProcess::NormalExit &&
             process.exitCode() == 0;
    };
    const QByteArray omarchy = "require(\"default.hypr.omarchy\")\n";
    const QByteArray require =
        "if package.searchpath(\"hypr.omaroll\", package.path) then require(\"hypr.omaroll\") end";

    // A config that ends in a return gets the require before it, since Lua
    // allows nothing after one, and comes back byte for byte.
    const QList<QPair<const char*, QByteArray>> returns = {
        {"return true", omarchy + "-- the end\nreturn true\n"},
        {"no trailing newline", omarchy + "return true"},
        {"CRLF", "require(\"default.hypr.omarchy\")\r\nreturn true -- done\r\n\r\n"},
        {"return in a function", omarchy + "local function f()\n  return 1\nend\nf()\n"},
    };
    for (const auto& [name, original] : returns) {
      write(config, original);
      auto result = HyprlandSetup::installRules(hypr);
      QVERIFY2(result.ok, qPrintable(QLatin1String(name) + u": " + result.message));
      const QByteArray installed = read(config);
      QVERIFY2(installed.contains(require), name);
      const qsizetype last = original.lastIndexOf("return true");
      if (last >= 0) {
        QVERIFY2(installed.indexOf(require) < installed.lastIndexOf("return true"), name);
        QVERIFY2(installed.endsWith(original.mid(last)), name);
      }
      if (!lua.isEmpty()) QVERIFY2(runLua("assert(loadfile(os.getenv('FILE')))", config), name);
      QVERIFY2(HyprlandSetup::removeRules(hypr).ok, name);
      QCOMPARE(read(config).toHex(), original.toHex());
      QVERIFY2(!QFile::exists(rules), name);
    }

    // A return Omaroll can't place a line around leaves everything alone.
    for (const QByteArray& original : {omarchy + "return {\n  ok = true,\n}\n",
                                       omarchy + "return\nend_of_config()\n"}) {
      write(config, original);
      const auto result = HyprlandSetup::installRules(hypr);
      QVERIFY(!result.ok);
      QVERIFY2(result.message.contains(QStringLiteral("return")), qPrintable(result.message));
      QCOMPARE(read(config), original);
      QVERIFY(!QFile::exists(rules));
    }

    // A require inside a long string loads nothing: install adds a real one,
    // and removal leaves the string alone.
    const QByteArray noted = omarchy + "local note = [==[\nrequire(\"hypr.omaroll\")\n]==]\n";
    write(config, noted);
    QCOMPARE(HyprlandSetup::rulesState(hypr), HyprlandSetup::RulesState::NotInstalled);
    QVERIFY(HyprlandSetup::installRules(hypr).ok);
    QVERIFY(read(config).contains(require));
    QCOMPARE(HyprlandSetup::rulesState(hypr), HyprlandSetup::RulesState::Installed);
    QVERIFY(HyprlandSetup::removeRules(hypr).ok);
    QCOMPARE(read(config), noted);

    // An omaroll.lua link to nothing is left as it is, with nothing written
    // through it.
    const QString missing = root.filePath(QStringLiteral("dotfiles-omaroll.lua"));
    QVERIFY(QFile::link(missing, rules));
    write(config, omarchy);
    auto result = HyprlandSetup::installRules(hypr);
    QVERIFY(!result.ok);
    QVERIFY2(result.message.contains(QStringLiteral("link")), qPrintable(result.message));
    QVERIFY(QFileInfo(rules).isSymLink());
    QVERIFY(!QFileInfo::exists(missing));
    QCOMPARE(read(config), omarchy);
    QVERIFY(QFile::remove(rules));

    // The written line loads the rules when they are there and skips them
    // when they are not, with no Omarchy helper on the path.
    if (lua.isEmpty()) QSKIP("no Lua interpreter to run the require with");
    QVERIFY(HyprlandSetup::installRules(hypr).ok);
    const QByteArray run = "package.path = os.getenv('DIR') .. '/?.lua'\n"
                           "local count = 0\n"
                           "o = { window = function() count = count + 1 end }\n" +
                           require + "\nassert(count == tonumber(os.getenv('FILE')))\n";
    QVERIFY(runLua(run, QStringLiteral("3")));
    QVERIFY(QFile::remove(rules));
    QVERIFY(runLua(run, QStringLiteral("0")));
    // The check itself fails when the count is wrong.
    QVERIFY(!runLua(run, QStringLiteral("1")));
  }

  void screenshotKeyComesFromTheBindings() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const QString hypr = root.filePath(QStringLiteral("hypr"));
    const QString omarchy = root.filePath(QStringLiteral("omarchy"));
    QVERIFY(QDir().mkpath(hypr));
    QVERIFY(QDir().mkpath(omarchy + QStringLiteral("/default/hypr/bindings")));
    // Nothing to read: the key Omarchy has always used.
    QCOMPARE(HyprlandSetup::screenshotKey(hypr, omarchy), QStringLiteral("Print Screen"));
    QFile defaults(omarchy + QStringLiteral("/default/hypr/bindings/utilities.lua"));
    QVERIFY(defaults.open(QIODevice::WriteOnly));
    defaults.write("o.bind(\"SUPER + CTRL + C\", \"Capture menu\", { menu = \"capture\" })\n"
                   "o.bind(\"PRINT\", \"Screenshot\", \"omarchy-capture-screenshot\")\n"
                   "o.bind(\"SUPER + CTRL + ALT + C\", \"Screenshot\", \"omarchy-capture-screenshot\")\n"
                   "o.bind(\"SUPER + CTRL + PRINT\", \"OCR\", \"omarchy-capture-text\")\n");
    defaults.close();
    QCOMPARE(HyprlandSetup::screenshotKey(hypr, omarchy), QStringLiteral("Print Screen"));
    // The user's own binding wins.
    QFile mine(hypr + QStringLiteral("/bindings.lua"));
    QVERIFY(mine.open(QIODevice::WriteOnly));
    mine.write("-- o.bind(\"SUPER + X\", \"Old\", \"omarchy-capture-screenshot\")\n"
               "o.bind(\"SUPER + SHIFT + s\", \"Screenshot\", \"omarchy-capture-screenshot region\")\n");
    mine.close();
    QCOMPARE(HyprlandSetup::screenshotKey(hypr, omarchy), QStringLiteral("Super + Shift + S"));

    const auto put = [](const QString& path, const QByteArray& bytes) {
      QFile file(path);
      QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
      file.write(bytes);
    };
    // Omarchy's own template binds with a nil description, and rebinds.
    put(hypr + QStringLiteral("/bindings.lua"),
        "o.bind(\"SUPER + SHIFT + S\", nil, \"omarchy-capture-screenshot\")\n");
    QCOMPARE(HyprlandSetup::screenshotKey(hypr, omarchy), QStringLiteral("Super + Shift + S"));
    put(hypr + QStringLiteral("/bindings.lua"),
        "o.rebind(\"SUPER + P\", \"Screenshot\", \"omarchy-capture-screenshot\")\n");
    QCOMPARE(HyprlandSetup::screenshotKey(hypr, omarchy), QStringLiteral("Super + P"));
    // An unbound or rebound default falls to the next one, and a block
    // comment binds nothing.
    put(hypr + QStringLiteral("/bindings.lua"),
        "--[[\no.bind(\"SUPER + X\", nil, \"omarchy-capture-screenshot\")\n]]\n"
        "hl.unbind(\"PRINT\")\n");
    QCOMPARE(HyprlandSetup::screenshotKey(hypr, omarchy), QStringLiteral("Super + Ctrl + Alt + C"));
    put(hypr + QStringLiteral("/bindings.lua"),
        "o.unbind(\"Print\")\no.rebind(\"SUPER + CTRL + ALT + C\", nil, \"other\")\n");
    QCOMPARE(HyprlandSetup::screenshotKey(hypr, omarchy), QString());
    // Lua's single quotes count the same.
    put(hypr + QStringLiteral("/bindings.lua"),
        "o.bind('SUPER + ALT + S', 'Screenshot', 'omarchy-capture-screenshot region')\n");
    QCOMPARE(HyprlandSetup::screenshotKey(hypr, omarchy), QStringLiteral("Super + Alt + S"));
    put(hypr + QStringLiteral("/bindings.lua"), "hl.unbind('PRINT')\n");
    QCOMPARE(HyprlandSetup::screenshotKey(hypr, omarchy), QStringLiteral("Super + Ctrl + Alt + C"));
    // With Omarchy's defaults off, only the user's bindings count.
    put(hypr + QStringLiteral("/bindings.lua"), "");
    put(hypr + QStringLiteral("/hyprland.lua"),
        "-- omarchy_default_bindings = false\nrequire(\"default.hypr.omarchy\")\n");
    QCOMPARE(HyprlandSetup::screenshotKey(hypr, omarchy), QStringLiteral("Print Screen"));
    put(hypr + QStringLiteral("/hyprland.lua"),
        "omarchy_default_bindings = false\nrequire(\"default.hypr.omarchy\")\n");
    QCOMPARE(HyprlandSetup::screenshotKey(hypr, omarchy), QString());

    // A later unbind or rebind of the user's own key drops it, in bindings.lua
    // or in hyprland.lua, which loads bindings.lua after Omarchy's defaults.
    put(hypr + QStringLiteral("/hyprland.lua"),
        "require(\"default.hypr.omarchy\")\nrequire(\"hypr.bindings\")\n");
    put(hypr + QStringLiteral("/bindings.lua"),
        "o.bind(\"SUPER + SHIFT + S\", nil, \"omarchy-capture-screenshot\")\no.unbind(\"SUPER + SHIFT + S\")\n");
    QCOMPARE(HyprlandSetup::screenshotKey(hypr, omarchy), QStringLiteral("Print Screen"));
    put(hypr + QStringLiteral("/bindings.lua"),
        "o.bind(\"SUPER + SHIFT + S\", nil, \"omarchy-capture-screenshot\")\n"
        "o.bind(\"SUPER + P\", nil, \"omarchy-capture-screenshot\")\n"
        "o.rebind(\"SUPER + SHIFT + S\", nil, \"other\")\n");
    QCOMPARE(HyprlandSetup::screenshotKey(hypr, omarchy), QStringLiteral("Super + P"));
    put(hypr + QStringLiteral("/hyprland.lua"),
        "require(\"default.hypr.omarchy\")\nrequire(\"hypr.bindings\")\n"
        "hl.unbind(\"SUPER + P\")\nhl.unbind(\"PRINT\")\n");
    QCOMPARE(HyprlandSetup::screenshotKey(hypr, omarchy), QStringLiteral("Super + Ctrl + Alt + C"));
  }

  void demoLibraryHasSimilarSets() {
    const DemoLibrary::Layout demo = DemoLibrary::build();
    QVERIFY(demo.complete);
    QStringList paths;
    for (const QFileInfo& info : QDir(demo.pictures).entryInfoList({QStringLiteral("*.jpg")}, QDir::Files,
                                                                  QDir::Name)) {
      paths << info.filePath();
    }
    QVERIFY(paths.size() >= 18);
    QList<SimilarityIndex::Signature> signatures;
    for (const QString& path : std::as_const(paths)) {
      signatures.append(SimilarityIndex::signatureOf(path));
      QVERIFY2(signatures.last().valid, qPrintable(path));
    }
    QList<QStringList> sets;
    for (const QList<int>& set : SimilarityIndex::group(signatures, {}, SimilarityIndex::Normal)) {
      QStringList names;
      for (int index : set) names << QFileInfo(paths[index]).fileName();
      names.sort();
      sets << names;
    }
    std::sort(sets.begin(), sets.end());
    const QList<QStringList> expected = {
        {QStringLiteral("coastal-wave-2.jpg"), QStringLiteral("coastal-wave-3.jpg"),
         QStringLiteral("coastal-wave.jpg")},
        {QStringLiteral("winter-cabin-small.jpg"), QStringLiteral("winter-cabin.jpg")},
    };
    QCOMPARE(sets, expected);
    // The copy is smaller, so Compare has a largest to mark.
    QCOMPARE(QImageReader(demo.pictures + QStringLiteral("/winter-cabin-small.jpg")).size(),
             QSize(768, 512));
  }

  void explicitStartParsingAndFirstVideo() {
    for (const auto& pair : QList<QPair<QString, qint64>>{{"0", 0}, {"83.5", 83500},
             {"01:23.5", 83500}, {"1:02:03", 3723000}}) {
      const auto parsed = LaunchRequest::parseStart(pair.first);
      QVERIFY(parsed.has_value());
      QCOMPARE(*parsed, pair.second);
    }
    for (const auto& value : QStringList{"", "-1", "nan", "1:60", "1:2:3:4", "1e99", "99999999999999999999"})
      QVERIFY(!LaunchRequest::parseStart(value));
    QCOMPARE(LaunchRequest::firstVideo({"/a.png", "/b.mp4", "/c.mkv"}), QStringLiteral("/b.mp4"));
    QVERIFY(LaunchRequest::firstVideo({"/a.png"}).isEmpty());

    // The time belongs to one window: another showing the same video never
    // takes it, it is used once, and opening other files drops it.
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString clip = dir.filePath("b.mp4");
    const QString other = dir.filePath("x.png");
    for (const QString& path : {clip, other}) {
      QFile file(path);
      QVERIFY(file.open(QIODevice::WriteOnly));
    }
    ViewerSession receiving;
    ViewerSession bystander;
    receiving.open({clip});
    bystander.open({clip});
    receiving.setStartPosition(clip, 1500);
    QCOMPARE(bystander.pendingStartPosition(clip), -1);
    QCOMPARE(receiving.pendingStartPosition(other), -1);
    QCOMPARE(receiving.takeStartPosition(clip), 1500);
    QCOMPARE(receiving.takeStartPosition(clip), -1);
    receiving.setStartPosition(clip, 0);
    receiving.open({other});
    QCOMPARE(receiving.pendingStartPosition(clip), -1);
    receiving.setStartPosition(clip, 0);
    receiving.clear();
    QCOMPARE(receiving.pendingStartPosition(clip), -1);
  }

  void singleInstanceForwardsStartAndSkippedNames() {
    const QString server = "omaroll-start-" + QString::number(QCoreApplication::applicationPid());
    SingleInstance first(server);
    QCOMPARE(first.claimOrNotify(), SingleInstance::Result::Primary);
    QSignalSpy activation(&first, &SingleInstance::activationRequested);
    auto sent = std::async(std::launch::async, [server] {
      SingleInstance sender(server);
      return sender.claimOrNotify({"/clip.mp4"}, false, 83500, {"/skip # 雪.txt"});
    });
    QTRY_VERIFY(sent.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready);
    QCOMPARE(sent.get(), SingleInstance::Result::Forwarded);
    QTRY_COMPARE(activation.size(), 1);
    QCOMPARE(activation.first().at(2).toLongLong(), 83500);
    QCOMPARE(activation.first().at(3).toStringList(), QStringList{"/skip # 雪.txt"});
  }

  void openRequestValidatesAndPreservesSelection() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString first = dir.filePath(QStringLiteral("a space # 雪.png"));
    const QString second = dir.filePath(QStringLiteral(".hidden.webp"));
    for (const QString& path : {first, second}) {
      QFile file(path);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write("fixture");
    }
    const QString alias = dir.filePath(QStringLiteral("alias.png"));
    QVERIFY(QFile::link(first, alias));
    const OpenRequest selection = OpenRequest::fromPaths({second, first, alias});
    QVERIFY(selection.error.isEmpty());
    QCOMPARE(selection.files, (QStringList{second, first}));
    QVERIFY(selection.folder.isEmpty());
    const OpenRequest folder = OpenRequest::fromPaths({dir.path()});
    QVERIFY(folder.error.isEmpty());
    QCOMPARE(folder.folder, dir.path());
    for (const QStringList& paths : {QStringList{QDir::homePath()}}) {
      const OpenRequest rejected = OpenRequest::fromPaths(paths);
      QVERIFY(!rejected.error.isEmpty());
      QVERIFY(rejected.files.isEmpty());
      QVERIFY(rejected.folder.isEmpty());
    }
    const auto mixed = OpenRequest::fromPaths({first, dir.filePath("missing.png"), dir.path()});
    QCOMPARE(mixed.files, QStringList{first});
    QVERIFY(mixed.error.isEmpty());
    QVERIFY(mixed.note().contains("missing.png"));
    // Explicit files do not pull in neighbors and may include dotfiles.
    const auto records = CaptureScanner::scan({{second, 1}, {first, 1}, {alias, 1}});
    QCOMPARE(records.size(), 2);
    QSet<QString> found;
    for (const auto& record : records) found.insert(record.path);
    QCOMPARE(found, (QSet<QString>{first, second}));
  }

  void singleInstanceAcceptsLegacyAndFragmentedRequests() {
    const QString server = QStringLiteral("omaroll-fragments-%1").arg(QCoreApplication::applicationPid());
    SingleInstance first(server);
    QCOMPARE(first.claimOrNotify(), SingleInstance::Result::Primary);
    QSignalSpy activation(&first, &SingleInstance::activationRequested);
    QLocalSocket sender;
    sender.connectToServer(server);
    QVERIFY(sender.waitForConnected());
    const QString path = QStringLiteral("/tmp/space # 雪.png");
    const QByteArray message = QJsonDocument(QJsonObject{{QStringLiteral("path"), path}}).toJson(QJsonDocument::Compact);
    sender.write(message.left(message.size() / 2));
    sender.flush();
    QTest::qWait(30);
    QCOMPARE(activation.size(), 0);
    sender.write(message.mid(message.size() / 2) + "\n");
    sender.flush();
    QTRY_COMPARE(activation.size(), 1);
    QCOMPARE(activation.first().first().toStringList(), QStringList{path});
  }

  void executableForwardsCanonicalSelectionAndSkipsInvalidEntries() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString first = dir.filePath(QStringLiteral("--render=雪.png"));
    const QString second = dir.filePath(QStringLiteral("a space #.webp"));
    for (const QString& path : {first, second}) {
      QFile file(path);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write("fixture");
    }
    const QByteArray oldDisplay = qgetenv("WAYLAND_DISPLAY");
    qputenv("WAYLAND_DISPLAY", QFileInfo(dir.path()).fileName().toUtf8());
    SingleInstance receiver;
    oldDisplay.isNull() ? qunsetenv("WAYLAND_DISPLAY") : qputenv("WAYLAND_DISPLAY", oldDisplay);
    QCOMPARE(receiver.claimOrNotify(), SingleInstance::Result::Primary);
    QSignalSpy activation(&receiver, &SingleInstance::activationRequested);
    QProcess process;
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
    environment.insert(QStringLiteral("QT_QPA_PLATFORMTHEME"), QString());
    environment.insert(QStringLiteral("WAYLAND_DISPLAY"), QFileInfo(dir.path()).fileName());
    environment.insert(QStringLiteral("QT_FORCE_STDERR_LOGGING"), QStringLiteral("1"));
    process.setProcessEnvironment(environment);
    process.setWorkingDirectory(dir.path());
    const QString binary = QCoreApplication::applicationDirPath() + QStringLiteral("/omaroll");
    process.start(binary, {QStringLiteral("--"), QFileInfo(first).fileName(), second, first});
    QTRY_VERIFY_WITH_TIMEOUT(process.state() == QProcess::NotRunning, 7000);
    QCOMPARE(process.exitCode(), 0);
    QTRY_COMPARE(activation.size(), 1);
    QCOMPARE(activation.first().first().toStringList(), (QStringList{first, second}));
    activation.clear();
    QList<QProcess*> launches;
    const auto cleanup = qScopeGuard([&] { qDeleteAll(launches); });
    for (int index = 0; index < 12; ++index) {
      auto* child = new QProcess;
      launches.append(child);
      child->setProcessEnvironment(environment);
      child->start(binary, {first});
    }
    QTRY_VERIFY_WITH_TIMEOUT(std::all_of(launches.cbegin(), launches.cend(), [](const auto* child) {
      return child->state() == QProcess::NotRunning;
    }), 10000);
    for (const auto* child : launches) QCOMPARE(child->exitCode(), 0);
    QCOMPARE(activation.size(), 12);
    activation.clear();
    const QString missing = dir.filePath(QStringLiteral("missing.png"));
    process.start(binary, {"--start", "00:02.5", first, missing});
    QTRY_VERIFY_WITH_TIMEOUT(process.state() == QProcess::NotRunning, 5000);
    QCOMPARE(process.exitCode(), 0);
    QTRY_COMPARE(activation.size(), 1);
    QCOMPARE(activation.first().at(0).toStringList(), QStringList{first});
    QCOMPARE(activation.first().at(2).toLongLong(), 2500);
    QCOMPARE(activation.first().at(3).toStringList(), QStringList{missing});
    activation.clear();
    process.start(binary, {missing});
    QVERIFY(process.waitForFinished(5000));
    QCOMPARE(process.exitCode(), 2);
    QVERIFY(process.readAllStandardError().contains("does not exist"));
    QVERIFY(activation.isEmpty());
  }

  void singleInstanceForwardsTheLibraryRequest() {
    const QString server = QStringLiteral("omaroll-library-%1").arg(QCoreApplication::applicationPid());
    SingleInstance first(server);
    QCOMPARE(first.claimOrNotify(), SingleInstance::Result::Primary);
    QSignalSpy activation(&first, &SingleInstance::activationRequested);
    const QString path = QStringLiteral("/tmp/a picture # 雪.png");
    auto forwarded = notifyInstance(server, {path}, true);
    QTRY_VERIFY(forwarded.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready);
    QCOMPARE(forwarded.get(), SingleInstance::Result::Forwarded);
    QTRY_COMPARE(activation.size(), 1);
    QCOMPARE(activation.first().at(0).toStringList(), QStringList{path});
    QVERIFY(activation.first().at(1).toBool());
    auto activated = notifyInstance(server, {path});
    QTRY_VERIFY(activated.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready);
    QCOMPARE(activated.get(), SingleInstance::Result::Forwarded);
    QTRY_COMPARE(activation.size(), 2);
    QVERIFY(!activation.last().at(1).toBool());
  }

  void viewerOpensOnlyPicturesAndVideos() {
    QVERIFY(ViewerSession::canOpen({QStringLiteral("/x/a.png"), QStringLiteral("/x/b.MP4"),
                                    QStringLiteral("/x/c.webp")}));
    QVERIFY(!ViewerSession::canOpen({QStringLiteral("/x/a.png"), QStringLiteral("/x/doc.pdf")}));
    QVERIFY(!ViewerSession::canOpen({QStringLiteral("/x/doc.PDF")}));
    QVERIFY(!ViewerSession::canOpen({}));
  }

  // A file manager hands over every type the desktop entry claims, so each
  // must open by the extension shared-mime-info gives it.
  void everyClaimedVideoTypeOpensByItsExtension() {
    QFile entry(QFINDTESTDATA("../packaging/io.github.tsouth89.omaroll.desktop"));
    QVERIFY(entry.open(QIODevice::ReadOnly | QIODevice::Text));
    QStringList claimed;
    for (const QString& line : QString::fromUtf8(entry.readAll()).split(QLatin1Char('\n'))) {
      if (line.startsWith(QStringLiteral("MimeType="))) {
        claimed = line.mid(9).split(QLatin1Char(';'), Qt::SkipEmptyParts);
      }
    }
    for (const QString& type : {QStringLiteral("video/3gpp2"), QStringLiteral("video/x-ms-asf"),
                                QStringLiteral("video/x-ogm+ogg")}) {
      QVERIFY2(claimed.contains(type), qPrintable(type));
    }
    const QMimeDatabase mimes;
    int checked = 0;
    for (const QString& name : std::as_const(claimed)) {
      const QMimeType type = mimes.mimeTypeForName(name);
      if (!type.isValid() || type.preferredSuffix().isEmpty() ||
          !(name.startsWith(QStringLiteral("video/")) ||
            type.name() == QStringLiteral("application/vnd.ms-asf"))) {
        continue;
      }
      QVERIFY2(CaptureScanner::isVideo(type.preferredSuffix()),
               qPrintable(name + QStringLiteral(" .") + type.preferredSuffix()));
      ++checked;
    }
    QVERIFY(checked >= 15);
    for (const QString& suffix : {QStringLiteral("asf"), QStringLiteral("ogm"),
                                  QStringLiteral("3g2"), QStringLiteral("VOB")}) {
      QVERIFY2(CaptureScanner::isVideo(suffix), qPrintable(suffix));
    }
    // Ambiguous suffixes open only after their content is checked, and
    // Blu-ray index and playlist files share video/mp2t's globs without
    // holding any video.
    const QStringList sniffedOnly = {"ts", "ogg", "mp2", "3ga"};
    const QStringList notMedia = {"bdm", "bdmv", "clpi", "cpi", "mpl", "mpls", "qtvr"};
    for (const auto& name : claimed) {
      if (name == u"inode/directory") continue;
      for (const auto& glob : mimes.mimeTypeForName(name).globPatterns()) {
        QString sample = glob;
        sample.replace("*", "sample");
        sample.replace("[0-9]", "1");
        const QString suffix = QFileInfo(sample).suffix().toLower();
        if (sniffedOnly.contains(suffix) || notMedia.contains(suffix)) {
          QVERIFY2(!CaptureScanner::isSupported(suffix), qPrintable(name + " " + glob));
          continue;
        }
        QVERIFY2(CaptureScanner::isSupported(CaptureScanner::mediaSuffix(sample)),
                 qPrintable(name + " " + glob));
      }
    }
  }

  void ambiguousSuffixesOpenByContentOnlyWhenChosen() {
    const QString ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (ffmpeg.isEmpty()) {
      QSKIP("ffmpeg is not installed");
    }
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto encode = [&](const QStringList& arguments) {
      QProcess encoder;
      encoder.start(ffmpeg, QStringList{QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"),
                                        QStringLiteral("error"), QStringLiteral("-f"),
                                        QStringLiteral("lavfi")} + arguments);
      return encoder.waitForFinished(10000) && encoder.exitStatus() == QProcess::NormalExit &&
             encoder.exitCode() == 0;
    };
    const QString stream = dir.filePath(QStringLiteral("recording.ts"));
    QVERIFY(encode({QStringLiteral("-i"), QStringLiteral("color=c=blue:s=64x36:d=0.5:r=10"),
                    QStringLiteral("-c:v"), QStringLiteral("mpeg2video"), QStringLiteral("-f"),
                    QStringLiteral("mpegts"), stream}));
    const QString song = dir.filePath(QStringLiteral("song.ogg"));
    const bool haveSong = encode({QStringLiteral("-i"), QStringLiteral("sine=d=0.5"),
                                  QStringLiteral("-c:a"), QStringLiteral("libopus"), song});
    QFile script(dir.filePath(QStringLiteral("app.ts")));
    QVERIFY(script.open(QIODevice::WriteOnly));
    script.write("export const answer: number = 42;\n");
    script.close();

    // Library scans and folder steps never list them by suffix.
    for (const QString& name : {QStringLiteral("recording.ts"), QStringLiteral("app.ts"),
                                QStringLiteral("song.ogg")}) {
      QVERIFY2(!CaptureScanner::isSupported(CaptureScanner::mediaSuffix(dir.filePath(name))),
               qPrintable(name));
    }
    const auto records = CaptureScanner::scan({{dir.path(), 1}});
    QVERIFY(records.isEmpty());

    // Chosen explicitly, a real transport stream opens as video; the rest don't.
    QVERIFY(CaptureScanner::isVideo(CaptureScanner::mediaSuffix(stream, true)));
    QVERIFY(CaptureScanner::isVideo(CaptureScanner::mediaSuffix(stream)));
    QVERIFY(!CaptureScanner::isSupported(CaptureScanner::mediaSuffix(script.fileName(), true)));
    if (haveSong) {
      QVERIFY(!CaptureScanner::isSupported(CaptureScanner::mediaSuffix(song, true)));
    }
    const OpenRequest request = OpenRequest::fromPaths({stream, script.fileName()});
    QCOMPARE(request.files, QStringList{QFileInfo(stream).canonicalFilePath()});
    QCOMPARE(request.skipped, QStringList{script.fileName()});
  }

  void extensionlessMediaOpensNavigatesAndAppearsInTheLibrary() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString folder = dir.filePath(QStringLiteral("pictures.with.dots"));
    QVERIFY(QDir().mkpath(folder));
    const DemoLibrary::Layout demo = DemoLibrary::build();
    const QStringList originals{
        QFINDTESTDATA("fixtures/viewer/transparent.png"),
        demo.pictures + QStringLiteral("/alpine-dawn.jpg"),
        QFINDTESTDATA("fixtures/viewer/animated.gif"),
        QFINDTESTDATA("fixtures/viewer/animated.webp"),
        demo.videos + QStringLiteral("/ocean-surface.mp4"),
        QFINDTESTDATA("fixtures/viewer/tracks.mkv")};
    QStringList paths;
    for (int i = 0; i < originals.size(); ++i) {
      QVERIFY(!originals.at(i).isEmpty());
      const QString path = folder + QStringLiteral("/media %1 # 雪").arg(i);
      QVERIFY(QFile::copy(originals.at(i), path));
      paths.append(path);
    }
    const OpenRequest opened = OpenRequest::fromPaths(paths);
    QVERIFY2(opened.error.isEmpty(), qPrintable(opened.error));
    QCOMPARE(opened.files, paths);
    QVERIFY(ViewerSession::canOpen(paths));
    QCOMPARE(ViewerSession::siblings(folder), paths);
    const auto records = CaptureScanner::scan({{folder, 1}});
    QCOMPARE(records.size(), paths.size());
    ViewerSession viewer;
    viewer.open(paths);
    AppSettings settings;
    CaptureModel model(&settings);
    model.addExtraFiles(paths);
    CaptureFilterModel proxy;
    proxy.setSourceModel(&model);
    for (int i = 0; i < paths.size(); ++i) {
      const bool video = i >= 4;
      const bool animated = i == 2 || i == 3;
      QVERIFY(viewer.jump(i) || i == 0);
      QCOMPARE(viewer.isVideo(), video);
      QCOMPARE(viewer.isAnimated(), animated);
      const int next = (i + 1) % paths.size();
      QCOMPARE(viewer.neighbourIsVideo(1), next >= 4);
      QCOMPARE(viewer.neighbourIsAnimated(1), next == 2 || next == 3);
      // Wait for the scan to finish rather than guessing how long a sanitizer
      // build takes to read these files.
      QVERIFY(QTest::qWaitFor([&] { return !model.scanning() && model.rowOf(paths.at(i)) >= 0; }, 60000));
      const auto& record = model.recordAt(model.rowOf(paths.at(i)));
      QCOMPARE(record.fileName, QFileInfo(paths.at(i)).fileName());
      QCOMPARE(record.isVideo(), video);
      QCOMPARE(record.animated, animated);
      QCOMPARE(proxy.isAnimatedAt(proxy.rowOf(paths.at(i))), animated);
      QVERIFY2(!ThumbnailCache::thumbnail(paths.at(i), QSize(64, 64), 1).isNull(),
               qPrintable(paths.at(i)));
      if (!video) {
        QImageReader reader(paths.at(i));
        QVERIFY2(!reader.read().isNull(), qPrintable(reader.errorString()));
      }
    }
    QVERIFY(!proxy.isAnimatedAt(-1));
    QVERIFY(!proxy.isAnimatedAt(proxy.rowCount()));
    // Edited copies keep the detected format rather than falling back to PNG.
    QCOMPARE(ImageEditor::outputPathFor(paths.at(1)), paths.at(1) + QStringLiteral("-edited.jpg"));
    QCOMPARE(ImageEditor::outputPathFor(paths.at(0)), paths.at(0) + QStringLiteral("-edited.png"));
  }

  void matroskaTrackHeadersCannotEscapeTheirParent() {
    QTemporaryDir dir;
    const QString path = dir.filePath("truncated-container");
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    // An EBML header with the matroska DocType, so the sniffer walks into the
    // segment, followed by the libFuzzer parent-boundary reproducer.
    const QByteArray bytes = QByteArray::fromHex("1a45dfa38b4282886d6174726f736b61") + QByteArray::fromBase64(
        "e6OAGFOAZ4sWVK5rIACGrhYa34CEg1SKEhJF36OAGFOAZ4sWVK5rIACGrhYagICEg1SKEhpF36OAGFOAZ4sWVK5rhq6Dg4ODg4ODgzaDg4OBgwODgQ==");
    QCOMPARE(file.write(bytes), bytes.size());
    file.close();
    QVERIFY(CaptureScanner::mediaSuffix(path, true).isEmpty());
  }

  // A minimal Matroska header: one track of the given type and codec, in a
  // segment of unknown size as a live recorder writes it.
  static QByteArray matroska(char trackType, const QByteArray& codec) {
    const QByteArray entry = QByteArray::fromHex("8381") + QByteArray(1, trackType) +
                             QByteArray(1, '\x86') + QByteArray(1, char(0x80 | codec.size())) + codec;
    const QByteArray tracks = QByteArray(1, '\xae') + QByteArray(1, char(0x80 | entry.size())) + entry;
    return QByteArray::fromHex("1a45dfa38b4282886d6174726f736b61") +
           QByteArray::fromHex("1853806701ffffffffffffff") + QByteArray::fromHex("1654ae6b") +
           QByteArray(1, char(0x80 | tracks.size())) + tracks;
  }

  void extensionlessDetectionRejectsNonMediaAndKeepsExtensionsAuthoritative() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    for (const auto& [type, codec] : {std::pair{char(1), QByteArray("V_VP9")},
                                      std::pair{char(1), QByteArray("V_MPEG4/ISO/AVC")}}) {
      const QString video = dir.filePath(QStringLiteral("live-recording"));
      QFile file(video);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write(matroska(type, codec));
      file.close();
      QCOMPARE(CaptureScanner::mediaSuffix(video), QStringLiteral("mkv"));
      QVERIFY(QFile::remove(video));
    }
    const QList<QByteArray> contents{
        {}, "ordinary text", QByteArray(1024, '\x01'),
        QByteArray::fromHex("7f454c4602010100000000000000000002003e00"),
        QByteArray::fromHex("504b03041400000008000000000000000000"),
        "<?xml version=\"1.0\"?><document>not an image</document>",
        QByteArray("RIFF\x24\x00\x00\x00WAVEfmt ", 16),
        // Audio-only Matroska: generic container type, no V_ codec.
        QByteArray::fromHex("1a45dfa3934282886d6174726f736b61") +
            QByteArray::fromHex("8685") + "A_AAC",
        // Audio-only again, with "86 82 V_" in a Void element after the track.
        // Only a CodecID inside a track entry counts.
        matroska(2, "A_AAC") + QByteArray::fromHex("ec848682565f")};
    for (int i = 0; i < contents.size(); ++i) {
      const QString path = dir.filePath(QStringLiteral("not-media-%1").arg(i));
      QFile file(path);
      QVERIFY(file.open(QIODevice::WriteOnly));
      QCOMPARE(file.write(contents.at(i)), contents.at(i).size());
      file.close();
      QVERIFY(!OpenRequest::fromPaths({path}).error.isEmpty());
      QVERIFY(!ViewerSession::canOpen({path}));
    }
    const QString disguised = dir.filePath(QStringLiteral("image.txt"));
    QVERIFY(QFile::copy(QFINDTESTDATA("fixtures/viewer/transparent.png"), disguised));
    QVERIFY(OpenRequest::fromPaths({disguised}).error.isEmpty());
    QVERIFY(ViewerSession::canOpen({disguised}));
    QVERIFY(CaptureScanner::scan({{dir.path(), 1}}).isEmpty());
    QVERIFY(CaptureScanner::mediaSuffix(dir.path()).isEmpty());
    QVERIFY(CaptureScanner::mediaSuffix(dir.filePath("missing")).isEmpty());
  }

  void extensionlessViewerRefreshesReplacedFilesOnReopenAndRelist() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("same-name"));
    QImage picture(24, 16, QImage::Format_RGB32);
    picture.fill(Qt::darkCyan);
    QVERIFY(picture.save(path, "PNG"));
    ViewerSession viewer;
    viewer.open({path});
    QTRY_COMPARE(viewer.count(), 1);
    QVERIFY(!viewer.isVideo());
    QVERIFY(!viewer.isAnimated());
    const auto replaceWith = [&](const QString& source) {
      QFile input(source);
      QVERIFY(input.open(QIODevice::ReadOnly));
      QSaveFile output(path);
      QVERIFY(output.open(QIODevice::WriteOnly));
      const QByteArray bytes = input.readAll();
      QCOMPARE(output.write(bytes), bytes.size());
      QVERIFY(output.commit());
    };
    const auto demo = DemoLibrary::build();
    replaceWith(demo.videos + QStringLiteral("/ocean-surface.mp4"));
    viewer.open({path});
    QVERIFY(viewer.isVideo());
    QVERIFY(!viewer.isAnimated());
    replaceWith(QFINDTESTDATA("fixtures/viewer/animated.gif"));
    QTRY_VERIFY_WITH_TIMEOUT(viewer.isAnimated(), 5000);
    QVERIFY(!viewer.isVideo());
    viewer.clear();
    QVERIFY(!viewer.isVideo());
    QVERIFY(!viewer.isAnimated());
  }

  void viewerListsPicturesAndVideosInNaturalNameOrder_data() {
    QTest::addColumn<QString>("localeName");
    QTest::newRow("minimal-environment") << QStringLiteral("C");
    QTest::newRow("english") << QStringLiteral("en_US");
    QTest::newRow("german") << QStringLiteral("de_DE");
  }

  void viewerListsPicturesAndVideosInNaturalNameOrder() {
    QFETCH(QString, localeName);
    const QLocale previousLocale;
    const auto restoreLocale = qScopeGuard([&] { QLocale::setDefault(previousLocale); });
    QLocale::setDefault(QLocale(localeName));
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    for (const QString& name :
         {QStringLiteral("shot 10.png"), QStringLiteral("shot 2.png"), QStringLiteral("Shot 1.jpg"),
          QStringLiteral("clip.mp4"), QStringLiteral("notes.pdf"), QStringLiteral("readme.txt"),
          QStringLiteral(".hidden.png"), QStringLiteral("no-suffix")}) {
      QFile file(dir.filePath(name));
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write("fixture");
    }
    QVERIFY(QDir(dir.path()).mkdir(QStringLiteral("nested.png")));
    const QStringList expected{dir.filePath(QStringLiteral("clip.mp4")),
                               dir.filePath(QStringLiteral("Shot 1.jpg")),
                               dir.filePath(QStringLiteral("shot 2.png")),
                               dir.filePath(QStringLiteral("shot 10.png"))};
    QCOMPARE(ViewerSession::siblings(dir.path(), dir.filePath(QStringLiteral("shot 2.png"))),
             expected);
    // The dotfile shows only when it is the one opened.
    const QString hidden = dir.filePath(QStringLiteral(".hidden.png"));
    const QStringList withHidden = ViewerSession::siblings(dir.path(), hidden);
    QCOMPARE(withHidden.size(), expected.size() + 1);
    QVERIFY(withHidden.contains(hidden));
  }

  void viewerStepsWrapsAndFollowsTheFolder() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto make = [&dir](const QString& name) {
      QFile file(dir.filePath(name));
      if (file.open(QIODevice::WriteOnly)) {
        file.write("fixture");
      }
      return dir.filePath(name);
    };
    const QString a = make(QStringLiteral("a.png"));
    const QString b = make(QStringLiteral("b.png"));
    const QString c = make(QStringLiteral("c.mp4"));
    QVERIFY(QFile::exists(a) && QFile::exists(b) && QFile::exists(c));

    ViewerSession session;
    session.open({b});
    // The opened file shows before the folder has been read.
    QCOMPARE(session.path(), b);
    QCOMPARE(session.fileName(), QStringLiteral("b.png"));
    QVERIFY(!session.isVideo());
    QTRY_COMPARE(session.count(), 3);
    QCOMPARE(session.index(), 1);
    QVERIFY(!session.selection());

    QVERIFY(session.step(1));
    QCOMPARE(session.path(), c);
    QVERIFY(session.isVideo());
    QVERIFY(session.step(1));
    QCOMPARE(session.path(), a);
    QVERIFY(session.step(-1));
    QCOMPARE(session.path(), c);
    QCOMPARE(session.neighbourUrl(1), QUrl::fromLocalFile(a));
    QCOMPARE(session.neighbourUrl(-1), QUrl::fromLocalFile(b));
    QVERIFY(session.neighbourIsVideo(0) == false);
    QVERIFY(session.jump(0));
    QCOMPARE(session.path(), a);
    QVERIFY(!session.jump(3));

    // A file landing in the folder joins; the one on screen going away is
    // replaced by whatever now sits in its place.
    const QString d = make(QStringLiteral("d.png"));
    QVERIFY(QFile::exists(d));
    QTRY_COMPARE_WITH_TIMEOUT(session.count(), 4, 5000);
    QCOMPARE(session.path(), a);
    QVERIFY(QFile::remove(a));
    QTRY_COMPARE_WITH_TIMEOUT(session.count(), 3, 5000);
    QCOMPARE(session.path(), b);
    QVERIFY(session.step(-1));
    QCOMPARE(session.path(), d);

    session.clear();
    QCOMPARE(session.count(), 0);
    QVERIFY(session.path().isEmpty());
    QVERIFY(!session.step(1));
  }

  void viewerKeepsASelectionAndMovesOnFromATrashedFile() {
    ViewerSession session;
    QSignalSpy emptied(&session, &ViewerSession::emptied);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir().mkpath(dir.filePath(QStringLiteral("x"))));
    QVERIFY(QDir().mkpath(dir.filePath(QStringLiteral("y"))));
    const QStringList paths{dir.filePath(QStringLiteral("x/3.png")),
                            dir.filePath(QStringLiteral("x/1.png")),
                            dir.filePath(QStringLiteral("y/2.mp4"))};
    for (const QString& path : paths) {
      QFile file(path);
      QVERIFY(file.open(QIODevice::WriteOnly));
    }
    session.open(paths);
    QVERIFY(session.selection());
    QCOMPARE(session.count(), 3);
    QCOMPARE(session.path(), paths.at(0));
    QVERIFY(session.jump(1));
    session.forget(paths.at(1));
    QCOMPARE(session.path(), paths.at(2));
    QCOMPARE(session.index(), 1);
    session.forget(paths.at(2));
    QCOMPARE(session.path(), paths.at(0));
    session.forget(QStringLiteral("/not/in/the/list.png"));
    QCOMPARE(session.count(), 1);
    QCOMPARE(emptied.size(), 0);
    session.forget(paths.at(0));
    QCOMPARE(session.count(), 0);
    QCOMPARE(emptied.size(), 1);

    QSignalSpy library(&session, &ViewerSession::libraryRequested);
    session.openInLibrary();
    QCOMPARE(library.size(), 0);
    session.open({QStringLiteral("/x/1.png"), QStringLiteral("/x/3.png")});
    session.openInLibrary();
    QCOMPARE(library.size(), 1);
    QCOMPARE(library.first().first().toString(), QStringLiteral("/x/1.png"));
  }

  // Once the last file is gone the session stops watching, so a file that
  // lands in the folder later cannot refill a viewer that has closed.
  void viewerStopsWatchingOnceItsLastFileIsGone() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString only = dir.filePath(QStringLiteral("only.png"));
    QVERIFY(QImage(4, 4, QImage::Format_RGB32).save(only));
    ViewerSession session;
    QSignalSpy emptied(&session, &ViewerSession::emptied);
    session.open({only});
    QTRY_VERIFY(!session.path().isEmpty());
    QTest::qWait(100);
    QVERIFY(QFile::remove(only));
    session.forget(only);
    QCOMPARE(session.count(), 0);
    QCOMPARE(emptied.size(), 1);
    QVERIFY(QImage(4, 4, QImage::Format_RGB32).save(dir.filePath(QStringLiteral("later.png"))));
    QTest::qWait(900);
    QCOMPARE(session.count(), 0);
    QCOMPARE(emptied.size(), 1);
  }

  // Only this process's viewers on the active workspace decide placement:
  // the library, other processes and other workspaces are left alone, and
  // nothing but a hex address ever reaches a dispatch.
  void hyprlandTilesOnlyThisProcessesViewersOnTheActiveWorkspace() {
    const auto client = [](const char* address, qint64 pid, const char* title, int workspace,
                           bool floating) {
      return QJsonObject{{"address", address},
                         {"pid", pid},
                         {"class", HyprlandPlacement::kWindowClass},
                         {"title", QString::fromUtf8(title)},
                         {"mapped", true},
                         {"floating", floating},
                         {"workspace", QJsonObject{{"id", workspace}, {"name", "x"}}}};
    };
    QJsonArray clients{
        client("0xa1", 42, "first.jpg · Omaroll", 1, true),
        client("0xa2", 42, "second.jpg · Omaroll", 1, false),
        client("0xa3", 42, "Omaroll", 1, true),
        client("0xa4", 7, "other.jpg · Omaroll", 1, true),
        client("0xa5", 42, "elsewhere.jpg · Omaroll", 2, true),
        client("0xzz\"; rm", 42, "odd.jpg · Omaroll", 1, true)};
    QJsonObject foreign = client("0xa6", 42, "foreign.jpg · Omaroll", 1, true);
    foreign.insert("class", "org.gnome.Loupe");
    clients.append(foreign);
    const QByteArray list = QJsonDocument(clients).toJson();
    const auto workspace = [](int id) { return QJsonDocument(QJsonObject{{"id", id}}).toJson(); };

    HyprlandPlacement::Plan plan = HyprlandPlacement::plan(list, workspace(1), 42);
    QCOMPARE(plan.viewers, 3);
    QVERIFY(plan.tileNew());
    QCOMPARE(plan.floating, QStringList{QStringLiteral("0xa1")});

    plan = HyprlandPlacement::plan(list, workspace(2), 42);
    QCOMPARE(plan.viewers, 1);
    QCOMPARE(plan.floating, QStringList{QStringLiteral("0xa5")});

    // Only the library here, or nothing of ours: the new viewer floats.
    QVERIFY(!HyprlandPlacement::plan(list, workspace(3), 42).tileNew());
    QVERIFY(!HyprlandPlacement::plan(list, workspace(1), 99).tileNew());
    QVERIFY(!HyprlandPlacement::plan(list, "not json", 42).tileNew());
    QVERIFY(!HyprlandPlacement::plan("[", workspace(1), 42).tileNew());
  }

  void viewerWindowIsTheSameNormalSizeForEveryFile() {
    // Most of a 16:9 screen, in its shape.
    QCOMPARE(ViewerSession::preferredWindowSize(QSize(1920, 1080)), QSize(1536, 864));
    QCOMPARE(ViewerSession::preferredWindowSize(QSize(1536, 864)), QSize(1229, 691));
    // An ultrawide gets 16:9 rather than a letterbox strip.
    QCOMPARE(ViewerSession::preferredWindowSize(QSize(3440, 1440)), QSize(2048, 1152));
    // A portrait screen still gets a landscape window, 4:3 across its width.
    QCOMPARE(ViewerSession::preferredWindowSize(QSize(1080, 1920)), QSize(864, 648));
    QCOMPARE(ViewerSession::preferredWindowSize(QSize(700, 500)), QSize(640, 480));
    QCOMPARE(ViewerSession::preferredWindowSize(QSize()), QSize(1180, 780));
  }


  void disabledXdgPictureDirectoryDoesNotScanHome() {
    const QByteArray previous = qgetenv("XDG_PICTURES_DIR");
    QVERIFY(qputenv("XDG_PICTURES_DIR", QDir::homePath().toUtf8()));
    QCOMPARE(CaptureLocations::pictures(), QDir::homePath() + QStringLiteral("/Pictures"));
    if (previous.isNull()) {
      qunsetenv("XDG_PICTURES_DIR");
    } else {
      QVERIFY(qputenv("XDG_PICTURES_DIR", previous));
    }
  }

  // Screenshots are where Omasnap saves them: its variable, Omarchy's, its
  // config file, then its default under Pictures, then Pictures itself.
  // OCR languages follow Omasnap's order too.
  void screenshotsAndOcrLanguagesFollowOmasnap() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QList<QByteArray> names{"OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR", "XDG_PICTURES_DIR",
                                  "XDG_CONFIG_HOME", "OMASNAP_OCR_LANGS", "OMARCHY_OCR_LANGS"};
    QHash<QByteArray, QByteArray> previous;
    for (const QByteArray& name : names) previous.insert(name, qgetenv(name.constData()));
    const auto restore = qScopeGuard([&] {
      for (const QByteArray& name : names) {
        const QByteArray value = previous.value(name);
        value.isNull() ? qunsetenv(name.constData()) : qputenv(name.constData(), value);
      }
    });
    for (const QByteArray& name : names) qunsetenv(name.constData());
    const QString pictures = dir.filePath(QStringLiteral("Pictures"));
    QVERIFY(QDir().mkpath(pictures));
    QVERIFY(qputenv("XDG_PICTURES_DIR", pictures.toUtf8()));
    QVERIFY(qputenv("XDG_CONFIG_HOME", dir.filePath(QStringLiteral("config")).toUtf8()));

    QCOMPARE(CaptureLocations::screenshots(), pictures);
    QVERIFY(QDir().mkpath(pictures + QStringLiteral("/Screenshots")));
    QCOMPARE(CaptureLocations::screenshots(), pictures + QStringLiteral("/Screenshots"));

    QVERIFY(QDir().mkpath(dir.filePath(QStringLiteral("config/omasnap"))));
    QFile config(dir.filePath(QStringLiteral("config/omasnap/omasnap.conf")));
    QVERIFY(config.open(QIODevice::WriteOnly));
    config.write("[editor]\ndirectory = /not/this\n[output]\n# directory = /nor/this\nautosave = true\n"
                 "directory = " + dir.filePath(QStringLiteral("Captures")).toUtf8() + " ; a comment\n[colors]\n");
    config.close();
    QCOMPARE(CaptureLocations::screenshots(), dir.filePath(QStringLiteral("Captures")));
    // Home itself is a real choice here, not a disabled XDG folder.
    QVERIFY(config.open(QIODevice::WriteOnly | QIODevice::Truncate));
    config.write("[output]\ndirectory = ~\n");
    config.close();
    QCOMPARE(CaptureLocations::screenshots(), QDir::homePath());
    QVERIFY(config.open(QIODevice::WriteOnly | QIODevice::Truncate));
    config.write("[output]\ndirectory = " + dir.filePath(QStringLiteral("Captures")).toUtf8() + "\n");
    config.close();

    QVERIFY(qputenv("OMARCHY_SCREENSHOT_DIR", "/omarchy/shots"));
    QCOMPARE(CaptureLocations::screenshots(), QStringLiteral("/omarchy/shots"));
    QVERIFY(qputenv("OMASNAP_SCREENSHOT_DIR", "/omasnap/shots"));
    QCOMPARE(CaptureLocations::screenshots(), QStringLiteral("/omasnap/shots"));

    QCOMPARE(CaptureLocations::ocrLanguages(), QStringLiteral("eng"));
    QVERIFY(qputenv("OMARCHY_OCR_LANGS", "deu+eng"));
    QCOMPARE(CaptureLocations::ocrLanguages(), QStringLiteral("deu+eng"));
    QVERIFY(qputenv("OMASNAP_OCR_LANGS", "tha+eng"));
    QCOMPARE(CaptureLocations::ocrLanguages(), QStringLiteral("tha+eng"));
  }

  void automaticFoldersAreVisibleCoalescedAndReportAvailability() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString pictures = dir.filePath(QStringLiteral("Pictures"));
    const QString videos = dir.filePath(QStringLiteral("Videos"));
    const QString downloads = dir.filePath(QStringLiteral("Downloads"));
    QVERIFY(QDir().mkpath(pictures));
    QVERIFY(QDir().mkpath(downloads));

    const QByteArray oldPictures = qgetenv("XDG_PICTURES_DIR");
    const QByteArray oldVideos = qgetenv("XDG_VIDEOS_DIR");
    const QByteArray oldDownloads = qgetenv("XDG_DOWNLOAD_DIR");
    const QByteArray oldShots = qgetenv("OMARCHY_SCREENSHOT_DIR");
    const QByteArray oldRecordings = qgetenv("OMARCHY_SCREENRECORD_DIR");
    const auto restore = qScopeGuard([&] {
      const auto putBack = [](const char* name, const QByteArray& value) {
        value.isNull() ? qunsetenv(name) : qputenv(name, value);
      };
      putBack("XDG_PICTURES_DIR", oldPictures);
      putBack("XDG_VIDEOS_DIR", oldVideos);
      putBack("XDG_DOWNLOAD_DIR", oldDownloads);
      qunsetenv("OMASNAP_SCREENSHOT_DIR");
      putBack("OMARCHY_SCREENSHOT_DIR", oldShots);
      putBack("OMARCHY_SCREENRECORD_DIR", oldRecordings);
    });
    QVERIFY(qputenv("XDG_PICTURES_DIR", pictures.toUtf8()));
    QVERIFY(qputenv("XDG_VIDEOS_DIR", videos.toUtf8()));
    QVERIFY(qputenv("XDG_DOWNLOAD_DIR", downloads.toUtf8()));
    QVERIFY(qputenv("OMASNAP_SCREENSHOT_DIR", pictures.toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENSHOT_DIR", pictures.toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENRECORD_DIR", videos.toUtf8()));

    AppSettings settings;
    settings.setScanDownloads(true);
    CaptureModel model(&settings);
    const QVariantList folders = model.automaticFolders();
    QCOMPARE(folders.size(), 3);

    QHash<QString, QVariantMap> byPath;
    for (const QVariant& value : folders) {
      const QVariantMap row = value.toMap();
      byPath.insert(row.value(QStringLiteral("path")).toString(), row);
    }
    QCOMPARE(byPath.value(pictures).value(QStringLiteral("label")).toString(),
             QStringLiteral("Screenshots + Pictures"));
    QVERIFY(byPath.value(pictures).value(QStringLiteral("available")).toBool());
    QCOMPARE(byPath.value(videos).value(QStringLiteral("label")).toString(),
             QStringLiteral("Screen recordings + Videos"));
    QVERIFY(!byPath.value(videos).value(QStringLiteral("available")).toBool());
    QVERIFY(byPath.value(downloads).value(QStringLiteral("available")).toBool());
    QVERIFY(model.folderAvailable(pictures));
    QVERIFY(!model.folderAvailable(videos));

    QSignalSpy changed(&model, &CaptureModel::automaticFoldersChanged);
    settings.setScanDownloads(false);
    QVERIFY(!changed.isEmpty());
    QCOMPARE(model.automaticFolders().size(), 2);
  }

  void folderTreeBuildsNestedSourcesAndCounts() {
    FolderTreeModel tree;
    QAbstractItemModelTester tester(&tree, QAbstractItemModelTester::FailureReportingMode::QtTest);
    const QVariantList sources{QVariantMap{{"path", "/a/b"}, {"label", "Pictures"}},
                               QVariantMap{{"path", "/a/bc"}, {"label", "Session"}},
                               QVariantMap{{"path", "/empty"}, {"label", "Empty"}}};
    tree.setFolders(sources, {"/a/b", "/a/b/trip/day", "/a/b/trip/night", "/a/bc/clip", "/outside"},
                    {{"/a/b", 9}, {"/a/b/trip", 7}, {"/a/b/trip/day", 3},
                     {"/a/b/trip/night", 4}, {"/a/bc", 2}, {"/a/bc/clip", 2}});
    QCOMPARE(tree.rowCount(), 3);
    const QModelIndex pictures = tree.index(0, 0);
    QCOMPARE(tree.data(pictures).toString(), QStringLiteral("Pictures"));
    QCOMPARE(tree.data(pictures, FolderTreeModel::MediaCountRole).toInt(), 9);
    QCOMPARE(tree.rowCount(pictures), 1);
    const QModelIndex trip = tree.index(0, 0, pictures);
    QCOMPARE(tree.pathForIndex(trip), QStringLiteral("/a/b/trip"));
    QCOMPARE(tree.parent(trip), pictures);
    QCOMPARE(tree.rowCount(trip), 2);
    QCOMPARE(tree.data(trip, FolderTreeModel::MediaCountRole).toInt(), 7);
    QCOMPARE(tree.pathForIndex(tree.index(0, 0, trip)), QStringLiteral("/a/b/trip/day"));
    QCOMPARE(tree.data(tree.index(1, 0, trip), FolderTreeModel::MediaCountRole).toInt(), 4);
    QCOMPARE(tree.parent(tree.indexForPath("/a/bc/clip")), tree.index(1, 0));
    QVERIFY(!tree.indexForPath("/outside").isValid());
    QVERIFY(!tree.parent(pictures).isValid());
    QCOMPARE(tree.rowCount(tree.index(2, 0)), 0);
    QCOMPARE(tree.data(tree.index(2, 0), FolderTreeModel::MediaCountRole).toInt(), 0);
  }

  void folderTreeNestedSourcesResolveToTheFirstRoot() {
    FolderTreeModel tree;
    const QVariantList sources{QVariantMap{{"path", "/p"}, {"label", "Pictures"}},
                               QVariantMap{{"path", "/p/trip"}, {"label", "trip"}}};
    tree.setFolders(sources, {"/p/trip/day"}, {});
    QCOMPARE(tree.rowCount(), 2);
    const QModelIndex pictures = tree.index(0, 0);
    const QModelIndex trip = tree.indexForPath("/p/trip");
    QCOMPARE(tree.parent(trip), pictures);
    QCOMPARE(tree.parent(tree.parent(tree.indexForPath("/p/trip/day"))), pictures);
    // The later root still exists with its own copy of the subtree.
    QCOMPARE(tree.rowCount(tree.index(1, 0)), 1);
  }

  void folderTreeCountChangesPreserveIndexesWithoutReset() {
    FolderTreeModel tree;
    QAbstractItemModelTester tester(&tree, QAbstractItemModelTester::FailureReportingMode::QtTest);
    const QVariantList sources{QVariantMap{{"path", "/library"}, {"label", "Library"}}};
    const QStringList folders{"/library/trip/day", "/library/other"};
    tree.setFolders(sources, folders,
                    {{"/library", 3}, {"/library/trip", 2}, {"/library/trip/day", 2}, {"/library/other", 1}});
    const QPersistentModelIndex day(tree.indexForPath("/library/trip/day"));
    QSignalSpy aboutToReset(&tree, &QAbstractItemModel::modelAboutToBeReset);
    QSignalSpy changed(&tree, &QAbstractItemModel::dataChanged);
    const QHash<QString, int> counts{{"/library", 4}, {"/library/trip", 3},
                                    {"/library/trip/day", 3}, {"/library/other", 1}};
    tree.setFolders(sources, folders, counts);
    QCOMPARE(aboutToReset.size(), 0);
    QCOMPARE(changed.size(), 3);
    QVERIFY(day.isValid());
    QCOMPARE(day, tree.indexForPath("/library/trip/day"));
    QCOMPARE(tree.data(day, FolderTreeModel::MediaCountRole).toInt(), 3);
    QSet<QString> changedPaths;
    for (const auto& signal : changed) {
      const QModelIndex first = qvariant_cast<QModelIndex>(signal.at(0));
      QCOMPARE(first, qvariant_cast<QModelIndex>(signal.at(1)));
      QCOMPARE(qvariant_cast<QList<int>>(signal.at(2)), QList<int>{FolderTreeModel::MediaCountRole});
      changedPaths.insert(tree.pathForIndex(first));
      QCOMPARE(tree.data(first, FolderTreeModel::MediaCountRole).toInt(), counts.value(tree.pathForIndex(first)));
    }
    QCOMPARE(changedPaths, (QSet<QString>{"/library", "/library/trip", "/library/trip/day"}));
    tree.setFolders(sources, folders, counts);
    QCOMPARE(changed.size(), 3);
    QCOMPARE(aboutToReset.size(), 0);
    tree.setFolders({QVariantMap{{"path", "/library"}, {"label", "Renamed library"}}}, folders, counts);
    QCOMPARE(aboutToReset.size(), 1);
    QVERIFY(!day.isValid());
  }

  void folderTreeUpdatesAfterIndexedFoldersChange() {
    FolderTreeModel tree;
    QAbstractItemModelTester tester(&tree, QAbstractItemModelTester::FailureReportingMode::QtTest);
    QSignalSpy reset(&tree, &QAbstractItemModel::modelReset);
    const QVariantList sources{QVariantMap{{"path", "/library"}, {"label", "Library"}}};
    tree.setFolders(sources, {"/library/old/leaf"}, {{"/library", 2}, {"/library/old", 2}});
    QVERIFY(tree.indexForPath("/library/old/leaf").isValid());
    tree.setFolders(sources, {"/library/new"}, {{"/library", 5}, {"/library/new", 5}});
    QCOMPARE(reset.size(), 2);
    QVERIFY(!tree.indexForPath("/library/old").isValid());
    QCOMPARE(tree.rowCount(tree.index(0, 0)), 1);
    QCOMPARE(tree.data(tree.indexForPath("/library/new"), FolderTreeModel::MediaCountRole).toInt(), 5);
    tree.setFolders({}, {}, {});
    QCOMPARE(tree.rowCount(), 0);
  }

  void folderTreeFollowsLibrarySourcesAndScans() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto restoreProfile = qScopeGuard([this] {
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.filePath("config"));
    const QList<QByteArray> names{"OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR", "OMARCHY_SCREENRECORD_DIR",
                                 "XDG_PICTURES_DIR", "XDG_VIDEOS_DIR", "XDG_DOWNLOAD_DIR"};
    const QStringList leaves{"Shots", "Shots", "Recordings", "Pictures", "Videos", "Downloads"};
    QList<QByteArray> previous;
    for (qsizetype i = 0; i < names.size(); ++i) {
      previous.append(qgetenv(names.at(i).constData()));
      QVERIFY(qputenv(names.at(i).constData(), dir.filePath(leaves.at(i)).toUtf8()));
      QVERIFY(QDir().mkpath(dir.filePath(leaves.at(i))));
    }
    const auto restoreEnvironment = qScopeGuard([&] {
      for (qsizetype i = 0; i < names.size(); ++i) {
        if (previous.at(i).isNull()) qunsetenv(names.at(i).constData());
        else qputenv(names.at(i).constData(), previous.at(i));
      }
    });
    const QString child = dir.filePath("Pictures/trip/day");
    const QString extra = dir.filePath("Additional");
    const QString session = dir.filePath("Session");
    for (const QString& path : {child, extra, session}) QVERIFY(QDir().mkpath(path));
    QImage image(12, 12, QImage::Format_RGB32);
    image.fill(Qt::red);
    QVERIFY(image.save(child + "/image.png"));
    AppSettings settings;
    QVERIFY(settings.addLibraryFolder(QUrl::fromLocalFile(extra)));
    CaptureModel library(&settings);
    CaptureFilterModel captures;
    captures.setSourceModel(&library);
    FolderTreeModel tree;
    tree.bind(&library, &captures);
    library.setExtraRoot(session);
    library.refresh();
    QTRY_VERIFY(tree.indexForPath(child).isValid());
    QTRY_COMPARE(tree.rowCount(), 7);
    QVERIFY(tree.indexForPath(extra).isValid());
    QVERIFY(tree.indexForPath(session).isValid());
    QCOMPARE(tree.data(tree.indexForPath(dir.filePath("Pictures")), FolderTreeModel::MediaCountRole).toInt(), 1);
    QVERIFY(QDir().mkpath(dir.filePath("Pictures/new")));
    QVERIFY(image.save(dir.filePath("Pictures/new/image.png")));
    library.refresh();
    QTRY_VERIFY(tree.indexForPath(dir.filePath("Pictures/new")).isValid());
    QCOMPARE(tree.data(tree.indexForPath(dir.filePath("Pictures")), FolderTreeModel::MediaCountRole).toInt(), 2);
    settings.setScanDownloads(false);
    QTRY_COMPARE(tree.rowCount(), 6);
    QVERIFY(!tree.indexForPath(dir.filePath("Downloads")).isValid());

    // Stock Omarchy writes captures into the broader media roots. A saved
    // additional folder pointing at that same root must not override its label.
    QVERIFY(qputenv("OMASNAP_SCREENSHOT_DIR", dir.filePath("Pictures").toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENSHOT_DIR", dir.filePath("Pictures").toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENRECORD_DIR", dir.filePath("Videos").toUtf8()));
    QVERIFY(settings.addLibraryFolder(QUrl::fromLocalFile(dir.filePath("Pictures"))));
    library.refresh();
    QTRY_VERIFY(!library.scanning());
    QTRY_COMPARE(tree.rowCount(), 4);
    QHash<QString, QString> labels;
    for (const QVariant& source : library.folderSources()) {
      const QVariantMap row = source.toMap();
      labels.insert(row.value("path").toString(), row.value("label").toString());
    }
    QCOMPARE(labels.value(dir.filePath("Pictures")), QStringLiteral("Pictures"));
    QCOMPARE(labels.value(dir.filePath("Videos")), QStringLiteral("Videos"));
    QCOMPARE(tree.data(tree.indexForPath(dir.filePath("Pictures")), FolderTreeModel::FolderNameRole).toString(),
             QStringLiteral("Pictures"));
  }

  void explicitlyOpenedSymlinkFileIsNotAFolderSource() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString target = dir.filePath("original.png");
    const QString alias = dir.filePath("alias.png");
    QImage image(12, 12, QImage::Format_RGB32);
    image.fill(Qt::red);
    QVERIFY(image.save(target));
    QVERIFY(QFile::link(target, alias));
    CaptureModel library(nullptr);
    QTRY_VERIFY(!library.scanning());
    library.addExtraFiles({alias});
    QTRY_VERIFY(library.rowOf(target) >= 0);
    QTRY_VERIFY(!library.scanning());
    for (const QVariant& source : library.folderSources()) {
      const QString path = source.toMap().value("path").toString();
      QVERIFY(path != target);
      QVERIFY(path != alias);
    }
  }

  void folderSidebarPreferencesDefaultPersistAndClamp() {
    QTemporaryDir profiles;
    QVERIFY(profiles.isValid());
    const auto restore = qScopeGuard([this] {
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, profiles.path());
    {
      AppSettings settings;
      QVERIFY(!settings.showFolderSidebar());
      QCOMPARE(settings.folderSidebarWidth(), 240);
      settings.setShowFolderSidebar(true);
      settings.setFolderSidebarWidth(320);
    }
    {
      AppSettings restored;
      QVERIFY(restored.showFolderSidebar());
      QCOMPARE(restored.folderSidebarWidth(), 320);
      restored.setFolderSidebarWidth(1);
      QCOMPARE(restored.folderSidebarWidth(), 180);
      restored.setFolderSidebarWidth(9999);
      QCOMPARE(restored.folderSidebarWidth(), 400);
    }
    QSettings stored(QSettings::IniFormat, QSettings::UserScope, "omaroll", "omaroll");
    stored.setValue("view/folderSidebarWidth", -100);
    stored.sync();
    QCOMPARE(AppSettings().folderSidebarWidth(), 180);
    stored.setValue("view/folderSidebarWidth", 9999);
    stored.sync();
    QCOMPARE(AppSettings().folderSidebarWidth(), 400);
  }

  void gridAndPreviewPreferencesPersistAndClamp() {
    AppSettings settings;
    QVERIFY(!settings.showGridFilenames());
    settings.setShowGridFilenames(true);
    settings.setPreviewWidth(720);
    settings.setPreviewHeight(480);
    AppSettings restored;
    QVERIFY(restored.showGridFilenames());
    QCOMPARE(restored.previewWidth(), 720);
    QCOMPARE(restored.previewHeight(), 480);
    restored.setPreviewWidth(1);
    restored.setPreviewHeight(1);
    QCOMPARE(restored.previewWidth(), 500);
    QCOMPARE(restored.previewHeight(), 360);
    restored.setPreviewWidth(100000);
    restored.setPreviewHeight(100000);
    QCOMPARE(restored.previewWidth(), 8192);
    QCOMPARE(restored.previewHeight(), 8192);
    restored.setShowGridFilenames(false);
    restored.setPreviewWidth(1000);
    restored.setPreviewHeight(700);
  }

  void additionalLibraryFoldersPersistAndRejectHome() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppSettings settings;
    QVERIFY(!settings.addLibraryFolder(QUrl::fromLocalFile(QDir::homePath())));
    QVERIFY(!settings.addLibraryFolder(QUrl::fromLocalFile(QDir::rootPath())));
    QVERIFY(settings.addLibraryFolder(QUrl::fromLocalFile(dir.path())));
    QVERIFY(!settings.addLibraryFolder(QUrl::fromLocalFile(dir.path())));
    QVERIFY(settings.libraryFolders().contains(dir.path()));
    settings.setImagePrimaryAction(QStringLiteral("view"));
    settings.setVideoPrimaryAction(QStringLiteral("play"));
    settings.setThumbnailCacheMb(512);
    settings.setTileWidth(320);
    settings.setSlideshowVideos(true);

    const QString unavailable = dir.path();
    QVERIFY(QDir(unavailable).removeRecursively());
    AppSettings restored;
    QVERIFY(restored.libraryFolders().contains(unavailable));
    QCOMPARE(restored.imagePrimaryAction(), QStringLiteral("view"));
    QCOMPARE(restored.videoPrimaryAction(), QStringLiteral("play"));
    QCOMPARE(restored.thumbnailCacheMb(), 512);
    QCOMPARE(restored.tileWidth(), 320);
    restored.setTileWidth(10);
    QCOMPARE(restored.tileWidth(), 160);
    restored.setTileWidth(5000);
    QCOMPARE(restored.tileWidth(), 480);
    restored.setTileWidth(240);
    QVERIFY(restored.slideshowVideos());
    restored.setImagePrimaryAction(QStringLiteral("invalid"));
    restored.setVideoPrimaryAction(QStringLiteral("invalid"));
    QCOMPARE(restored.imagePrimaryAction(), QStringLiteral("view"));
    QCOMPARE(restored.videoPrimaryAction(), QStringLiteral("play"));
    restored.removeLibraryFolder(unavailable);
    QVERIFY(!restored.libraryFolders().contains(unavailable));
    restored.setImagePrimaryAction(QStringLiteral("matte"));
    restored.setVideoPrimaryAction(QStringLiteral("trim"));
    restored.setThumbnailCacheMb(256);
    restored.setSlideshowVideos(false);
  }

  void themeUsesLauncherSurfaceColorAndAlpha() {
    QTemporaryDir state;
    QTemporaryDir config;
    QVERIFY(state.isValid());
    QVERIFY(config.isValid());

    const QString root = state.filePath(QStringLiteral("omarchy/current"));
    QVERIFY(QDir().mkpath(root + QStringLiteral("/theme")));
    QFile colors(root + QStringLiteral("/theme/colors.toml"));
    QVERIFY(colors.open(QIODevice::WriteOnly | QIODevice::Text));
    colors.write("mode = \"dark\"\nbackground = \"#101820\"\n"
                 "darker_background = \"#05080a\"\nforeground = \"#f0f0f0\"\n");
    colors.close();

    QFile shell(root + QStringLiteral("/theme/shell.toml"));
    QVERIFY(shell.open(QIODevice::WriteOnly | QIODevice::Text));
    shell.write("[launcher]\nbackground = \"#223344\"\nbackground-alpha = 0.73\n");
    shell.close();

    OmarchyTheme theme(state.path(), config.path());
    QVERIFY(theme.omarchyAvailable());
    QCOMPARE(theme.surfaceBackground(), QColor(QStringLiteral("#223344")));
    QCOMPARE(theme.surfaceAlpha(), 0.73);

    QVERIFY(shell.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
    shell.write("[launcher]\nbackground = \"#445566\"\nbackground-alpha = 0.91\n");
    shell.close();
    QTRY_COMPARE_WITH_TIMEOUT(theme.surfaceBackground(), QColor(QStringLiteral("#445566")), 1500);
    QTRY_COMPARE_WITH_TIMEOUT(theme.surfaceAlpha(), 0.91, 1500);

    QVERIFY(shell.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
    shell.write("[launcher]\nbackground = \"not-a-color\"\nbackground-alpha = 4.0\n");
    shell.close();
    QTRY_COMPARE_WITH_TIMEOUT(theme.surfaceBackground(), QColor(QStringLiteral("#05080a")), 1500);
    QTRY_COMPARE_WITH_TIMEOUT(theme.surfaceAlpha(), 1.0, 1500);
  }

  void themeResolvesCompactTerminalPalette() {
    QTemporaryDir state;
    QTemporaryDir config;
    QVERIFY(state.isValid());
    QVERIFY(config.isValid());

    const QString root = state.filePath(QStringLiteral("omarchy/current"));
    QVERIFY(QDir().mkpath(root + QStringLiteral("/theme")));
    QFile colors(root + QStringLiteral("/theme/colors.toml"));
    QVERIFY(colors.open(QIODevice::WriteOnly | QIODevice::Text));
    colors.write("accent = \"#589df6\"\nselection = \"#b5d5ff\"\n"
                 "background = \"#1d2837\"\nforeground = \"#ffffff\"\n"
                 "color0 = \"#000000\"\ncolor1 = \"#f9555f\"\n"
                 "color2 = \"#21b089\"\ncolor3 = \"#fef02a\"\n"
                 "color4 = \"#589df6\"\ncolor5 = \"#944d95\"\n"
                 "color6 = \"#1f9ee7\"\ncolor7 = \"#bbbbbb\"\n"
                 "color8 = \"#555555\"\ncolor9 = \"#fa8c8f\"\n"
                 "color10 = \"#35bb9a\"\ncolor11 = \"#ffff55\"\n"
                 "color12 = \"#589df6\"\ncolor13 = \"#e75699\"\n"
                 "color14 = \"#3979bc\"\ncolor15 = \"#ffffff\"\n");
    colors.close();

    OmarchyTheme theme(state.path(), config.path());
    QVERIFY(theme.omarchyAvailable());
    QCOMPARE(theme.mode(), QStringLiteral("dark"));
    QCOMPARE(theme.accent(), QColor(QStringLiteral("#589df6")));
    QCOMPARE(theme.selection(), QColor(QStringLiteral("#b5d5ff")));
    QCOMPARE(theme.background(), QColor(QStringLiteral("#1d2837")));
    QCOMPARE(theme.darkBackground(), QColor(QStringLiteral("#161e29")));
    QCOMPARE(theme.darkerBackground(), QColor(QStringLiteral("#0f141c")));
    QCOMPARE(theme.surfaceBackground(), QColor(QStringLiteral("#0f141c")));
    QCOMPARE(theme.lighterBackground(), QColor(QStringLiteral("#1d2837")));
    QCOMPARE(theme.darkForeground(), QColor(QStringLiteral("#555555")));
    QCOMPARE(theme.lightForeground(), QColor(QStringLiteral("#ffffff")));
    QCOMPARE(theme.brightForeground(), QColor(QStringLiteral("#ffffff")));
    QCOMPARE(theme.muted(), QColor(QStringLiteral("#555555")));
    QCOMPARE(theme.red(), QColor(QStringLiteral("#f9555f")));
    QCOMPARE(theme.green(), QColor(QStringLiteral("#21b089")));
    QCOMPARE(theme.yellow(), QColor(QStringLiteral("#fef02a")));
    QCOMPARE(theme.blue(), QColor(QStringLiteral("#589df6")));
  }

  void themeFallsBackAccentToTerminalBlue() {
    QTemporaryDir state;
    QTemporaryDir config;
    QVERIFY(state.isValid());
    QVERIFY(config.isValid());

    const QString root = state.filePath(QStringLiteral("omarchy/current"));
    QVERIFY(QDir().mkpath(root + QStringLiteral("/theme")));
    QFile colors(root + QStringLiteral("/theme/colors.toml"));
    QVERIFY(colors.open(QIODevice::WriteOnly | QIODevice::Text));
    colors.write("background = \"#16181d\"\nforeground = \"#c5c5d2\"\n"
                 "color4 = \"#6c9ef8\"\n");
    colors.close();

    OmarchyTheme theme(state.path(), config.path());
    QVERIFY(theme.omarchyAvailable());
    QCOMPARE(theme.accent(), QColor(QStringLiteral("#6c9ef8")));
  }

  void themeResolvesLegacySemanticNames() {
    QTemporaryDir state;
    QTemporaryDir config;
    QVERIFY(state.isValid());
    QVERIFY(config.isValid());

    const QString root = state.filePath(QStringLiteral("omarchy/current"));
    QVERIFY(QDir().mkpath(root + QStringLiteral("/theme")));
    QFile colors(root + QStringLiteral("/theme/colors.toml"));
    QVERIFY(colors.open(QIODevice::WriteOnly | QIODevice::Text));
    colors.write("mode = \"dark\"\naccent = \"#fcef0c\"\n"
                 "bg = \"#1b1d1e\"\ndark_bg = \"#353738\"\n"
                 "darker_bg = \"#1a1b1c\"\nlighter_bg = \"#1b1d1e\"\n"
                 "fg = \"#a7a8a3\"\ndark_fg = \"#8a8c89\"\n"
                 "light_fg = \"#c5c5be\"\nbright_fg = \"#dadad5\"\n");
    colors.close();

    OmarchyTheme theme(state.path(), config.path());
    QVERIFY(theme.omarchyAvailable());
    QCOMPARE(theme.background(), QColor(QStringLiteral("#1b1d1e")));
    QCOMPARE(theme.darkBackground(), QColor(QStringLiteral("#353738")));
    QCOMPARE(theme.darkerBackground(), QColor(QStringLiteral("#1a1b1c")));
    QCOMPARE(theme.lighterBackground(), QColor(QStringLiteral("#1b1d1e")));
    QCOMPARE(theme.foreground(), QColor(QStringLiteral("#a7a8a3")));
    QCOMPARE(theme.darkForeground(), QColor(QStringLiteral("#8a8c89")));
    QCOMPARE(theme.lightForeground(), QColor(QStringLiteral("#c5c5be")));
    QCOMPARE(theme.brightForeground(), QColor(QStringLiteral("#dadad5")));
  }

  void themeFindsLegacyOmarchyLocation() {
    QTemporaryDir state;
    QTemporaryDir config;
    QVERIFY(state.isValid());
    QVERIFY(config.isValid());

    const QString root = config.filePath(QStringLiteral("omarchy/current"));
    QVERIFY(QDir().mkpath(root + QStringLiteral("/theme")));
    QFile colors(root + QStringLiteral("/theme/colors.toml"));
    QVERIFY(colors.open(QIODevice::WriteOnly | QIODevice::Text));
    colors.write("background = \"#202040\"\nforeground = \"#eeeeff\"\n"
                 "accent = \"#6060ff\"\n");
    colors.close();

    QFile name(root + QStringLiteral("/theme.name"));
    QVERIFY(name.open(QIODevice::WriteOnly | QIODevice::Text));
    name.write("legacy-blue\n");
    name.close();

    OmarchyTheme theme(state.path(), config.path());
    QVERIFY(theme.omarchyAvailable());
    QCOMPARE(theme.themeName(), QStringLiteral("Legacy Blue"));
    QCOMPARE(theme.background(), QColor(QStringLiteral("#202040")));
    QCOMPARE(theme.accent(), QColor(QStringLiteral("#6060ff")));
  }

  void themeFollowsAtomicDirectoryReplacement() {
    QTemporaryDir state;
    QTemporaryDir config;
    QVERIFY(state.isValid());
    QVERIFY(config.isValid());

    const QString root = state.filePath(QStringLiteral("omarchy/current"));
    const QString themePath = root + QStringLiteral("/theme");
    QVERIFY(QDir().mkpath(themePath));
    QFile colors(themePath + QStringLiteral("/colors.toml"));
    QVERIFY(colors.open(QIODevice::WriteOnly | QIODevice::Text));
    colors.write("background = \"#101020\"\nforeground = \"#eeeeff\"\n");
    colors.close();

    OmarchyTheme theme(state.path(), config.path());
    QCOMPARE(theme.background(), QColor(QStringLiteral("#101020")));

    const QString nextPath = root + QStringLiteral("/next-theme");
    QVERIFY(QDir().mkpath(nextPath));
    QFile nextColors(nextPath + QStringLiteral("/colors.toml"));
    QVERIFY(nextColors.open(QIODevice::WriteOnly | QIODevice::Text));
    nextColors.write("background = \"#302010\"\nforeground = \"#fff0ee\"\n");
    nextColors.close();

    QVERIFY(QDir(themePath).removeRecursively());
    QVERIFY(QDir(root).rename(QStringLiteral("next-theme"), QStringLiteral("theme")));
    QTRY_COMPARE_WITH_TIMEOUT(theme.background(), QColor(QStringLiteral("#302010")), 3000);
  }

  void themeUsesMachineLauncherOverride() {
    QTemporaryDir state;
    QTemporaryDir config;
    QVERIFY(state.isValid());
    QVERIFY(config.isValid());

    const QString themePath = state.filePath(QStringLiteral("omarchy/current/theme"));
    QVERIFY(QDir().mkpath(themePath));
    QFile colors(themePath + QStringLiteral("/colors.toml"));
    QVERIFY(colors.open(QIODevice::WriteOnly | QIODevice::Text));
    colors.write("background = \"#101820\"\nforeground = \"#f0f0f0\"\n");
    colors.close();
    QFile shell(themePath + QStringLiteral("/shell.toml"));
    QVERIFY(shell.open(QIODevice::WriteOnly | QIODevice::Text));
    shell.write("[launcher]\nbackground = \"#223344\"\nbackground-alpha = 0.73\n");
    shell.close();

    const QString userRoot = config.filePath(QStringLiteral("omarchy"));
    QVERIFY(QDir().mkpath(userRoot));
    QFile userShell(userRoot + QStringLiteral("/shell.toml"));
    QVERIFY(userShell.open(QIODevice::WriteOnly | QIODevice::Text));
    userShell.write("[launcher]\nbackground = \"#445566\"\nbackground-alpha = 0.91\n");
    userShell.close();

    OmarchyTheme theme(state.path(), config.path());
    QCOMPARE(theme.surfaceBackground(), QColor(QStringLiteral("#445566")));
    QCOMPARE(theme.surfaceAlpha(), 0.91);

    QVERIFY(userShell.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
    userShell.write("[launcher]\nbackground = \"#667788\"\nbackground-alpha = 0.64\n");
    userShell.close();
    QTRY_COMPARE_WITH_TIMEOUT(theme.surfaceBackground(), QColor(QStringLiteral("#667788")), 1500);
    QTRY_COMPARE_WITH_TIMEOUT(theme.surfaceAlpha(), 0.64, 1500);

    QVERIFY(userShell.remove());
    QTRY_COMPARE_WITH_TIMEOUT(theme.surfaceBackground(), QColor(QStringLiteral("#223344")), 1500);
    QTRY_COMPARE_WITH_TIMEOUT(theme.surfaceAlpha(), 0.73, 1500);
  }

  void themeTextSizeDefaultsToTwelve() {
    QTemporaryDir state;
    QTemporaryDir config;
    QVERIFY(state.isValid());
    QVERIFY(config.isValid());

    OmarchyTheme theme(state.path(), config.path());
    QCOMPARE(theme.textSize(), 12);
    QCOMPARE(theme.textScale(), 1.0);
    QCOMPARE(theme.controlScale(), 1.0);
  }

  void themeTextSizeFollowsOmarchyLive() {
    QTemporaryDir state;
    QTemporaryDir config;
    QVERIFY(state.isValid());
    QVERIFY(config.isValid());

    const QString themePath = state.filePath(QStringLiteral("omarchy/current/theme"));
    QVERIFY(QDir().mkpath(themePath));
    QFile colors(themePath + QStringLiteral("/colors.toml"));
    QVERIFY(colors.open(QIODevice::WriteOnly | QIODevice::Text));
    colors.write("background = \"#101820\"\nforeground = \"#f0f0f0\"\n");
    colors.close();
    // The theme's own size, beside a same-named key in another section that
    // must not be read.
    QFile shell(themePath + QStringLiteral("/shell.toml"));
    QVERIFY(shell.open(QIODevice::WriteOnly | QIODevice::Text));
    shell.write("[bar]\nbase-size = 19\n\n[font]\nbase-size = 14 # theme\n");
    shell.close();

    OmarchyTheme theme(state.path(), config.path());
    QCOMPARE(theme.textSize(), 14);
    QCOMPARE(theme.textScale(), 14.0 / 12.0);
    QCOMPARE(theme.controlScale(), 14.0 / 12.0);

    // `omarchy display text size 16` writes the user's override, which wins
    // over the theme and applies without a restart.
    const QString userRoot = config.filePath(QStringLiteral("omarchy"));
    QVERIFY(QDir().mkpath(userRoot));
    QSignalSpy changed(&theme, &OmarchyTheme::themeChanged);
    const auto writeUser = [&](const QByteArray &content) {
      QFile userShell(userRoot + QStringLiteral("/shell.toml"));
      QVERIFY(userShell.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
      userShell.write(content);
    };
    writeUser("[launcher]\nbackground-alpha = 0.9\n\n[font]\nbase-size = 16\n");
    QTRY_COMPARE_WITH_TIMEOUT(theme.textSize(), 16, 3000);
    QVERIFY(changed.count() >= 1);
    QCOMPARE(theme.textScale(), 16.0 / 12.0);

    // Out of Omarchy's range is held to it.
    writeUser("[font]\nbase-size = 40\n");
    QTRY_COMPARE_WITH_TIMEOUT(theme.textSize(), 20, 3000);
    writeUser("[font]\nbase-size = 3\n");
    QTRY_COMPARE_WITH_TIMEOUT(theme.textSize(), 9, 3000);
    QCOMPARE(theme.textScale(), 0.75);
    // Smaller text keeps the controls at their size.
    QCOMPARE(theme.controlScale(), 1.0);

    // A value that is not a whole number is ignored: the theme's size holds.
    writeUser("[font]\nbase-size = 13\n");
    QTRY_COMPARE_WITH_TIMEOUT(theme.textSize(), 13, 3000);
    writeUser("[font]\nbase-size = large\n");
    QTRY_COMPARE_WITH_TIMEOUT(theme.textSize(), 14, 3000);
    writeUser("[font]\nbase-size = 15.5\n");
    theme.reload();
    QCOMPARE(theme.textSize(), 14);
    writeUser("[font]\nbase-size = \"18\"\n");
    QTRY_COMPARE_WITH_TIMEOUT(theme.textSize(), 18, 3000);

    // `omarchy display text size reset` removes the line.
    writeUser("[font]\n");
    QTRY_COMPARE_WITH_TIMEOUT(theme.textSize(), 14, 3000);
    QVERIFY(QFile::remove(userRoot + QStringLiteral("/shell.toml")));
    theme.reload();
    QCOMPARE(theme.textSize(), 14);
  }

  void themeTextSizeWorksWithoutAnOmarchyTheme() {
    QTemporaryDir state;
    QTemporaryDir config;
    QVERIFY(state.isValid());
    QVERIFY(config.isValid());
    const QString userRoot = config.filePath(QStringLiteral("omarchy"));
    QVERIFY(QDir().mkpath(userRoot));
    QFile userShell(userRoot + QStringLiteral("/shell.toml"));
    QVERIFY(userShell.open(QIODevice::WriteOnly | QIODevice::Text));
    userShell.write("[font]\nbase-size = 20\n");
    userShell.close();

    OmarchyTheme theme(state.path(), config.path());
    QVERIFY(!theme.omarchyAvailable());
    QCOMPARE(theme.textSize(), 20);
    QCOMPARE(theme.controlScale(), 20.0 / 12.0);
  }

  void albumsFollowMovesAndNeverGuessBetweenDuplicates() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString album = QStringLiteral("Move test");
    AppSettings settings;
    settings.deleteAlbum(album);
    QVERIFY(settings.createAlbum(album));

    QImage image(12, 12, QImage::Format_RGB32);
    image.fill(Qt::magenta);
    const QString original = dir.filePath(QStringLiteral("original.png"));
    QVERIFY(image.save(original, "PNG"));
    QVERIFY(settings.addToAlbum(album, {original}));
    QCOMPARE(settings.albumPaths(album), QStringList {original});

    const QString renamed = dir.filePath(QStringLiteral("renamed.png"));
    QVERIFY(QFile::rename(original, renamed));
    CaptureRecord renamedRecord;
    renamedRecord.path = renamed;
    renamedRecord.bytes = QFileInfo(renamed).size();
    settings.reconcileAlbums({renamedRecord});
    QCOMPARE(settings.albumPaths(album), QStringList {renamed});
    AppSettings afterRename;
    QCOMPARE(afterRename.albumPaths(album), QStringList {renamed});

    // Copy then remove gives the file a new inode, like a move between
    // filesystems. The content identity still repairs the album entry.
    const QString copied = dir.filePath(QStringLiteral("copied.png"));
    QVERIFY(QFile::copy(renamed, copied));
    QVERIFY(QFile::remove(renamed));
    CaptureRecord copiedRecord;
    copiedRecord.path = copied;
    copiedRecord.bytes = QFileInfo(copied).size();
    settings.reconcileAlbums({copiedRecord});
    QCOMPARE(settings.albumPaths(album), QStringList {copied});

    const QString duplicateA = dir.filePath(QStringLiteral("duplicate-a.png"));
    const QString duplicateB = dir.filePath(QStringLiteral("duplicate-b.png"));
    QVERIFY(QFile::copy(copied, duplicateA));
    QVERIFY(QFile::copy(copied, duplicateB));
    QVERIFY(QFile::remove(copied));
    CaptureRecord a;
    a.path = duplicateA;
    a.bytes = QFileInfo(duplicateA).size();
    CaptureRecord b;
    b.path = duplicateB;
    b.bytes = QFileInfo(duplicateB).size();
    settings.reconcileAlbums({a, b});
    QVERIFY(settings.albumPaths(album).isEmpty());

    AppSettings restored;
    QVERIFY(restored.albumNames().contains(album));
    restored.reconcileAlbums({a, b});
    QVERIFY(restored.albumPaths(album).isEmpty());
    QCOMPARE(restored.albumItemCount(album), 1);
    QCOMPARE(restored.unavailableAlbumItemCount(album), 1);
    restored.removeUnavailableFromAlbum(album);
    QCOMPARE(restored.albumItemCount(album), 0);
    restored.deleteAlbum(album);
  }

  // --- Classification ---------------------------------------------------

  void albumInodeMatchNeedsTheSizeToAgree() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("screenshot-2026-09-02_12-00-00.png"));
    QImage(64, 64, QImage::Format_RGB32).save(path);

    AppSettings settings;
    QVERIFY(settings.createAlbum(QStringLiteral("Inode")));
    QVERIFY(settings.addToAlbum(QStringLiteral("Inode"), {path}));
    QCOMPARE(settings.unavailableAlbumItemCount(QStringLiteral("Inode")), 0);

    // Pretend the inode number was handed to a different file: same path,
    // same device and inode on disk, but the entry remembers another size.
    QSettings stored(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("omaroll"),
                     QStringLiteral("omaroll"));
    QVariantMap albums = stored.value(QStringLiteral("library/albums")).toMap();
    QVariantList entries = albums.value(QStringLiteral("Inode")).toList();
    QCOMPARE(entries.size(), 1);
    QVariantMap entry = entries.first().toMap();
    entry.insert(QStringLiteral("bytes"), entry.value(QStringLiteral("bytes")).toLongLong() + 1);
    entry.insert(QStringLiteral("fingerprint"), QByteArray("not-this-file"));
    entries[0] = entry;
    albums.insert(QStringLiteral("Inode"), entries);
    stored.setValue(QStringLiteral("library/albums"), albums);
    stored.sync();

    AppSettings restored;
    QCOMPARE(restored.unavailableAlbumItemCount(QStringLiteral("Inode")), 1);

    CaptureRecord record;
    record.path = path;
    record.bytes = QFileInfo(path).size();
    record.modified = QFileInfo(path).lastModified().toMSecsSinceEpoch();
    restored.reconcileAlbums({record});
    QCOMPARE(restored.unavailableAlbumItemCount(QStringLiteral("Inode")), 1);
    restored.deleteAlbum(QStringLiteral("Inode"));
  }

  void tagsAndSmartCollectionsPersistAndFollowRenames() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString suffix = QString::number(QRandomGenerator::global()->generate());
    const QString tag = QStringLiteral("Tag ") + suffix;
    const QString collection = QStringLiteral("Smart ") + suffix;
    const QString original = dir.filePath(QStringLiteral("original.png"));
    const QString renamed = dir.filePath(QStringLiteral("renamed.png"));
    QImage image(24, 18, QImage::Format_RGB32);
    image.fill(Qt::cyan);
    QVERIFY(image.save(original, "PNG"));

    AppSettings settings;
    QVERIFY(settings.createTag(tag));
    QVERIFY(settings.addTag(tag, {original}));
    QCOMPARE(settings.tagsForPath(original), QStringList {tag});
    QCOMPARE(settings.tagItemCount(tag), 1);

    // A slash nests. The parent's paths and count include the child's, the
    // names come back in tree order, and creating a deep tag fills in the
    // levels above it. Deleting a parent takes its children with it.
    const QString child = tag + QStringLiteral("/ Japan ");
    const QString other = dir.filePath(QStringLiteral("other.png"));
    QVERIFY(image.save(other, "PNG"));
    QVERIFY(settings.createTag(child));
    const QString childName = tag + QStringLiteral("/Japan");
    QVERIFY(settings.tagNames().contains(childName));
    QVERIFY(!settings.createTag(QStringLiteral(" / / ")));
    QVERIFY(settings.addTag(childName, {other}));
    QCOMPARE(settings.tagPaths(childName), QStringList {other});
    QCOMPARE(settings.tagPaths(tag), QStringList({original, other}));
    QCOMPARE(settings.tagItemCount(tag), 2);
    QVERIFY(settings.tagNames().indexOf(tag) < settings.tagNames().indexOf(childName));
    const QString deep = QStringLiteral("Auto ") + suffix + QStringLiteral("/Level/Leaf");
    QVERIFY(settings.createTag(deep));
    QVERIFY(settings.tagNames().contains(QStringLiteral("Auto ") + suffix));
    QVERIFY(settings.tagNames().contains(QStringLiteral("Auto ") + suffix + QStringLiteral("/Level")));
    settings.deleteTag(QStringLiteral("Auto ") + suffix);
    QVERIFY(!settings.tagNames().contains(deep));

    QVariantMap view;
    view.insert(QStringLiteral("kind"), CaptureRecord::Picture);
    view.insert(QStringLiteral("favorites"), true);
    view.insert(QStringLiteral("tag"), tag);
    QVERIFY(settings.saveSmartCollection(collection, view));

    AppSettings restored;
    QCOMPARE(restored.tagPaths(tag), QStringList({original, other}));
    QCOMPARE(restored.smartCollection(collection), view);
    QVERIFY(QFile::rename(original, renamed));
    restored.relocatePath(original, renamed);
    QCOMPARE(restored.tagPaths(tag), QStringList({renamed, other}));
    QCOMPARE(restored.tagsForPath(renamed), QStringList {tag});

    AppSettings finalRestore;
    QCOMPARE(finalRestore.tagPaths(tag), QStringList({renamed, other}));
    QCOMPARE(finalRestore.smartCollection(collection), view);
    finalRestore.deleteTag(tag);
    QVERIFY(!finalRestore.tagNames().contains(childName));
    finalRestore.deleteSmartCollection(collection);
  }

  void renamingCollectionsMovesMembershipAndNests() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString suffix = QString::number(QRandomGenerator::global()->generate());
    const QString album = QStringLiteral("Album ") + suffix;
    const QString albumTarget = QStringLiteral("Album renamed ") + suffix;
    const QString otherAlbum = QStringLiteral("Other ") + suffix;

    const QString file = dir.filePath(QStringLiteral("member.png"));
    QImage(10, 10, QImage::Format_RGB32).save(file);
    const QString other = dir.filePath(QStringLiteral("other.png"));
    QImage(10, 10, QImage::Format_RGB32).save(other);

    AppSettings settings;
    settings.deleteAlbum(album);
    settings.deleteAlbum(albumTarget);
    settings.deleteAlbum(otherAlbum);
    QVERIFY(settings.createAlbum(album));
    QVERIFY(settings.addToAlbum(album, {file}));

    // Renaming keeps the membership and drops the old key.
    QVERIFY(settings.renameAlbum(album, albumTarget));
    QVERIFY(!settings.albumNames().contains(album));
    QCOMPARE(settings.albumPaths(albumTarget), QStringList {file});

    // A clash is refused, and the existing album is left whole.
    QVERIFY(settings.createAlbum(otherAlbum));
    QVERIFY(!settings.renameAlbum(albumTarget, otherAlbum));
    QCOMPARE(settings.albumPaths(albumTarget), QStringList {file});
    QCOMPARE(settings.albumPaths(otherAlbum), QStringList {});

    // Tags: renaming a parent renames every nested tag and keeps membership.
    const QString tag = QStringLiteral("Travel ") + suffix;
    const QString child = tag + QStringLiteral("/Japan");
    const QString tagTarget = QStringLiteral("Trips ") + suffix;
    settings.deleteTag(tag);
    settings.deleteTag(tagTarget);
    QVERIFY(settings.createTag(child));
    QVERIFY(settings.addTag(tag, {file}));
    QVERIFY(settings.addTag(child, {other}));
    QCOMPARE(settings.tagPaths(tag), QStringList({file, other}));

    // Saved views hold the tag by name, so a rename must follow them too.
    const QString view = QStringLiteral("View ") + suffix;
    QVariantMap viewMap;
    viewMap.insert(QStringLiteral("tag"), tag);
    QVERIFY(settings.saveSmartCollection(view, viewMap));
    QVariantMap childView;
    childView.insert(QStringLiteral("tag"), child);
    QVERIFY(settings.saveSmartCollection(view + QStringLiteral("-child"), childView));

    QVERIFY(settings.renameTag(tag, tagTarget));
    QVERIFY(!settings.tagNames().contains(tag));
    QVERIFY(!settings.tagNames().contains(child));
    QVERIFY(settings.tagNames().contains(tagTarget));
    QVERIFY(settings.tagNames().contains(tagTarget + QStringLiteral("/Japan")));
    QCOMPARE(settings.tagPaths(tagTarget), QStringList({file, other}));
    QCOMPARE(settings.tagPaths(tagTarget + QStringLiteral("/Japan")), QStringList {other});
    QCOMPARE(settings.tagsForPath(file), QStringList {tagTarget});
    QCOMPARE(settings.smartCollection(view).value(QStringLiteral("tag")).toString(), tagTarget);
    QCOMPARE(settings.smartCollection(view + QStringLiteral("-child"))
                 .value(QStringLiteral("tag"))
                 .toString(),
             tagTarget + QStringLiteral("/Japan"));

    // Renaming into its own subtree, or onto an existing tag, is refused.
    QVERIFY(!settings.renameTag(tagTarget, tagTarget + QStringLiteral("/Nested")));
    const QString existing = QStringLiteral("Existing ") + suffix;
    settings.deleteTag(existing);
    QVERIFY(settings.createTag(existing));
    QVERIFY(!settings.renameTag(tagTarget, existing));
    QCOMPARE(settings.tagPaths(tagTarget), QStringList({file, other}));

    // Both renames survive a reload.
    AppSettings restored;
    QCOMPARE(restored.albumPaths(albumTarget), QStringList {file});
    QCOMPARE(restored.tagPaths(tagTarget + QStringLiteral("/Japan")), QStringList {other});

    restored.deleteAlbum(albumTarget);
    restored.deleteAlbum(otherAlbum);
    restored.deleteTag(tagTarget);
    restored.deleteTag(existing);
    restored.deleteSmartCollection(view);
    restored.deleteSmartCollection(view + QStringLiteral("-child"));
  }

  void malformedNestedOrganizationNeverReplacesProfile() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       dir.filePath(QStringLiteral("profile")));
    const auto restoreProfile = qScopeGuard([this] {
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
    const QString media = dir.filePath(QStringLiteral("member.bmp"));
    QFile mediaFile(media);
    QVERIFY(mediaFile.open(QIODevice::WriteOnly));
    QCOMPARE(mediaFile.write("member"), qint64(6));
    mediaFile.close();
    AppSettings settings;
    QVERIFY(settings.createAlbum(QStringLiteral("Keep")));
    QVERIFY(settings.addToAlbum(QStringLiteral("Keep"), {media}));
    QVERIFY(settings.createTag(QStringLiteral("Tag")));
    QVERIFY(settings.addTag(QStringLiteral("Tag"), {media}));
    settings.setFavorite({media}, true);
    settings.setHidden({media}, true);
    settings.setRating({media}, 3);
    settings.setCaption(media, QStringLiteral("Keep caption"));
    QVERIFY(settings.saveSmartCollection(QStringLiteral("View"), {{QStringLiteral("tag"), QStringLiteral("Tag")}}));
    const QString backup = dir.filePath(QStringLiteral("backup.json"));
    QVERIFY(settings.exportOrganization(backup).value(QStringLiteral("ok")).toBool());
    QFile file(backup);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QJsonObject expected = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    expected.remove(QStringLiteral("exportedAt"));
    const QJsonObject member = expected.value(QStringLiteral("albums")).toObject()
        .value(QStringLiteral("Keep")).toArray().first().toObject();
    QList<QPair<QString, QJsonValue>> malformed = {
        {QStringLiteral("albums"), QJsonObject{{QStringLiteral("Keep"), QStringLiteral("broken")}}},
        {QStringLiteral("tags"), QJsonObject{{QStringLiteral("Tag"), QJsonArray{false}}}},
        {QStringLiteral("favorites"), QJsonArray{false}},
        {QStringLiteral("hidden"), QJsonArray{QString()}},
        {QStringLiteral("ratings"), QJsonObject{{media, 1.5}}},
        {QStringLiteral("ratings"), QJsonObject{{media, QStringLiteral("3")}}},
        {QStringLiteral("captions"), QJsonObject{{media, 12}}},
        {QStringLiteral("smartCollections"), QJsonObject{{QStringLiteral("View"), QJsonArray{}}}},
        {QStringLiteral("smartCollections"), QJsonObject{{QStringLiteral("View"), QJsonObject{{QStringLiteral("favorites"), 1}}}}},
        {QStringLiteral("smartCollections"), QJsonObject{{QStringLiteral("View"), QJsonObject{{QStringLiteral("tag"), false}}}}},
        {QStringLiteral("smartCollections"), QJsonObject{{QStringLiteral("View"), QJsonObject{{QStringLiteral("kind"), 1.5}}}}}};
    const QList<QPair<QString, QJsonValue>> fields = {
        {QStringLiteral("path"), false}, {QStringLiteral("path"), QString()},
        {QStringLiteral("bytes"), QJsonValue(QJsonValue::Undefined)},
        {QStringLiteral("bytes"), -2}, {QStringLiteral("bytes"), 1.5},
        {QStringLiteral("modified"), QStringLiteral("10")},
        {QStringLiteral("fingerprint"), QStringLiteral("not base64!")},
        {QStringLiteral("fingerprint"), QString::fromLatin1(QByteArray(31, 'x').toBase64())},
        {QStringLiteral("device"), 1}, {QStringLiteral("inode"), QStringLiteral("invalid")}};
    for (const QString& section : {QStringLiteral("albums"), QStringLiteral("tags")}) {
      for (const auto& field : fields) {
        QJsonObject row = member;
        row.insert(field.first, field.second);
        malformed.append({section, QJsonObject{{QStringLiteral("Keep"), QJsonArray{row}}}});
      }
    }
    QSignalSpy marksChanged(&settings, &AppSettings::marksChanged);
    QSettings stored(QSettings::IniFormat, QSettings::UserScope,
                     QStringLiteral("omaroll"), QStringLiteral("omaroll"));
    stored.sync();
    QFile ini(stored.fileName());
    QVERIFY(ini.open(QIODevice::ReadOnly));
    const QByteArray before = ini.readAll();
    ini.close();
    for (const auto& damage : malformed) {
      QJsonObject root = expected;
      root.insert(damage.first, damage.second);
      QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
      file.write(QJsonDocument(root).toJson());
      file.close();
      QVERIFY(!settings.importOrganization(backup).value(QStringLiteral("ok")).toBool());
      QVERIFY(settings.canUndo());
      QVERIFY(settings.exportOrganization(backup).value(QStringLiteral("ok")).toBool());
      QVERIFY(file.open(QIODevice::ReadOnly));
      QJsonObject after = QJsonDocument::fromJson(file.readAll()).object();
      file.close();
      after.remove(QStringLiteral("exportedAt"));
      QCOMPARE(after, expected);
      stored.sync();
      QVERIFY(ini.open(QIODevice::ReadOnly));
      QCOMPARE(ini.readAll(), before);
      ini.close();
    }
    QCOMPARE(marksChanged.size(), 0);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QVERIFY(file.resize(16 * 1024 * 1024 + 1));
    file.close();
    QVERIFY(!settings.importOrganization(backup).value(QStringLiteral("ok")).toBool());
    QCOMPARE(settings.albumPaths(QStringLiteral("Keep")), QStringList{media});
  }

  void organizationRestoreRollsBackFailedPersistence() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // Its own backups too, so other tests' snapshots cannot make this launch look incomplete.
    const auto restoreProfile = scratchProfile(dir);
    AppSettings settings;
    settings.setFavorite({QStringLiteral("/old.bmp")}, true);
    QVERIFY(settings.createAlbum(QStringLiteral("Old")));
    const QString backup = dir.filePath(QStringLiteral("backup.json"));
    QVERIFY(settings.exportOrganization(backup).value(QStringLiteral("ok")).toBool());
    QFile file(backup);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QJsonObject replacement = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    replacement.insert(QStringLiteral("favorites"), QJsonArray{QStringLiteral("/new.bmp")});
    replacement.insert(QStringLiteral("albums"), QJsonObject{{QStringLiteral("New"), QJsonArray{}}});
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(QJsonDocument(replacement).toJson());
    file.close();
    QSettings stored(QSettings::IniFormat, QSettings::UserScope,
                     QStringLiteral("omaroll"), QStringLiteral("omaroll"));
    stored.sync();
    const QString ini = stored.fileName();
    const QString saved = ini + QStringLiteral(".saved");
    QVERIFY(QFile::rename(ini, saved));
    QVERIFY(QDir().mkpath(ini)); // Deterministic write failure, even as root.
    const auto restoreFile = qScopeGuard([&] {
      QDir().rmdir(ini);
      QFile::rename(saved, ini);
    });
    QSignalSpy changed(&settings, &AppSettings::marksChanged);
    QSignalSpy error(&settings, &AppSettings::organizationErrorChanged);
    QVERIFY(!settings.importOrganization(backup).value(QStringLiteral("ok")).toBool());
    QVERIFY(settings.isFavorite(QStringLiteral("/old.bmp")));
    QVERIFY(!settings.isFavorite(QStringLiteral("/new.bmp")));
    QCOMPARE(settings.albumNames(), QStringList{QStringLiteral("Old")});
    QVERIFY(settings.canUndo());
    QCOMPARE(changed.size(), 0);
    QCOMPARE(error.size(), 1);
    QVERIFY(!settings.organizationError().isEmpty());
    QVERIFY(!settings.createTag(QStringLiteral("Cannot save")));
    QVERIFY(!settings.organizationError().isEmpty());
  }

  void automaticOrganizationSnapshotsRotateAndRecover() {
    QTemporaryDir dir;
    const auto oldData = qgetenv("XDG_DATA_HOME");
    qputenv("XDG_DATA_HOME", dir.filePath("data").toUtf8());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.filePath("config"));
    const auto reset = qScopeGuard([&] {
      qputenv("XDG_DATA_HOME", oldData);
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_scratch.filePath("config"));
    });
    QString ini, backups;
    {
      AppSettings settings;
      QVERIFY(settings.createAlbum("Remember me"));
      QSettings stored(QSettings::IniFormat, QSettings::UserScope, "omaroll", "omaroll");
      ini = stored.fileName();
      backups = settings.backupDirectory();
      QDir backupDir(backups);
      settings.flushBackups();
      for (const auto& name : backupDir.entryList(QDir::Files)) QVERIFY(backupDir.remove(name));
      const QDate today = QDate::currentDate();
      for (int day = 40; day >= 0; --day) QVERIFY(settings.snapshotOrganization(today.addDays(-day)));
      QCOMPARE(backupDir.entryList({"daily-*.json"}, QDir::Files).size(), 7);
      QCOMPARE(backupDir.entryList({"weekly-*.json"}, QDir::Files).size(), 4);
      const QString latest = backupDir.filePath("daily-" + today.toString(Qt::ISODate) + ".json");
      QFile snapshot(latest);
      QVERIFY(snapshot.open(QIODevice::ReadOnly));
      const auto bytes = snapshot.readAll();
      snapshot.close();
      QVERIFY(settings.createAlbum("Later change"));
      QVERIFY(settings.snapshotOrganization());
      QVERIFY(snapshot.open(QIODevice::ReadOnly));
      QCOMPARE(snapshot.readAll(), bytes); // Daily snapshot is immutable.
      snapshot.close();
      // Snapshots hold file paths, so only the owner can read them.
      const auto permissions = QFileInfo(latest).permissions();
      QVERIFY(!(permissions & (QFileDevice::ReadGroup | QFileDevice::ReadOther)));
      QVERIFY(!(QFileInfo(backups).permissions() & (QFileDevice::ReadOther | QFileDevice::ExeOther)));
      QVERIFY(settings.importOrganization(latest).value("ok").toBool());
      QCOMPARE(settings.albumNames(), QStringList{"Remember me"});
      QCOMPARE(backupDir.entryList({"before-restore-*.json"}, QDir::Files).size(), 1);
      // Every retained snapshot is readable by the current importer, and the
      // pre-restore copies stay bounded.
      for (const QString& name : backupDir.entryList({"daily-*.json", "weekly-*.json"}, QDir::Files)) {
        const auto result = settings.importOrganization(backupDir.filePath(name));
        QVERIFY2(result.value("ok").toBool(), qPrintable(name + ": " + result.value("message").toString()));
      }
      QCOMPARE(backupDir.entryList({"before-restore-*.json"}, QDir::Files).size(), 4);
      QCOMPARE(settings.albumNames(), QStringList{"Remember me"});
    }
    // Unreadable newest snapshots must fall back without mutating settings.
    // This week's copy is dated Monday, which can be today.
    const QDate today = QDate::currentDate();
    for (const QString& name : {"daily-" + today.toString(Qt::ISODate) + ".json",
                                "weekly-" + today.addDays(1 - today.dayOfWeek()).toString(Qt::ISODate) + ".json"}) {
      QFile broken(QDir(backups).filePath(name));
      QVERIFY(broken.open(QIODevice::WriteOnly));
      QVERIFY(broken.write("{broken") > 0);
    }
    QFile damaged(ini);
    QVERIFY(damaged.open(QIODevice::WriteOnly));
    const QByteArray bad("[library]\nsortMode=3\n[truncated\n");
    QCOMPARE(damaged.write(bad), bad.size());
    damaged.close();
    {
      AppSettings settings;
      QVERIFY(settings.canRestoreOrganization());
      QVERIFY(!settings.organizationError().isEmpty());
      QCOMPARE(settings.sortMode(), 3);
      const auto restored = settings.restoreLastGoodBackup();
      QVERIFY(restored.value("ok").toBool());
      // Yesterday's snapshot, since today's could not be read.
      QCOMPARE(restored.value("backupDate").toDate(), today.addDays(-1));
      QVERIFY(settings.albumNames().contains("Remember me"));
      QVERIFY(settings.organizationError().isEmpty());
      QVERIFY(!settings.canRestoreOrganization());
      QVERIFY(settings.createTag("After recovery"));
    }
    QDir config(QFileInfo(ini).absolutePath());
    const auto preserved = config.entryList({"*.damaged-*"}, QDir::Files);
    QCOMPARE(preserved.size(), 1);
    QFile original(config.filePath(preserved.first()));
    QVERIFY(original.open(QIODevice::ReadOnly));
    QCOMPARE(original.readAll(), bad);
    AppSettings restarted;
    QVERIFY(restarted.albumNames().contains("Remember me"));
    QVERIFY(restarted.tagNames().contains("After recovery"));
    // Preferences that were still readable in the damaged file survive recovery.
    QCOMPARE(restarted.sortMode(), 3);
  }

  static QByteArray readAllOf(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
  }

  static QString todaysSnapshot(const AppSettings& settings) {
    return QDir(settings.backupDirectory())
        .filePath(QStringLiteral("daily-%1.json").arg(QDate::currentDate().toString(Qt::ISODate)));
  }

  // Steady editing keeps postponing the refresh, but never past its cap, so a
  // long session that ends in a crash still has most of its changes saved.
  void todaysSnapshotRefreshesDuringSteadyEditing() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto reset = scratchProfile(dir);
    AppSettings settings;
    QVERIFY(settings.createAlbum(QStringLiteral("Start")));
    settings.flushBackups();
    settings.setBackupRefreshDelay(400);
    settings.setBackupRefreshMaxWait(600);
    QElapsedTimer editing;
    editing.start();
    bool saved = false;
    for (int n = 0; editing.elapsed() < 3000 && !saved; ++n) {
      QVERIFY(settings.createTag(QStringLiteral("steady%1").arg(n)));
      QTest::qWait(100);
      settings.flushBackups();
      saved = readAllOf(todaysSnapshot(settings)).contains("steady0");
    }
    QVERIFY2(saved, "the refresh waited for the editing to stop");
  }

  // A process handing the instance on writes its owed snapshot first, and
  // nothing after: the next instance's backup is not replaced by it.
  void finishedBackupsLeaveTheNextInstancesSnapshotAlone() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto reset = scratchProfile(dir);
    QString daily;
    QByteArray successor;
    {
      AppSettings settings;
      QVERIFY(settings.createAlbum(QStringLiteral("Start")));
      settings.flushBackups();
      daily = todaysSnapshot(settings);
      // Owed: the refresh is minutes away.
      QVERIFY(settings.createTag(QStringLiteral("Outgoing")));
      settings.finishBackups();
      QVERIFY(readAllOf(daily).contains("Outgoing"));
      successor = readAllOf(daily).replace("Outgoing", "Incoming");
      writeSmallFile(daily, successor);
      // A change that still reaches it is saved, but takes no snapshot.
      QVERIFY(settings.createTag(QStringLiteral("Late")));
      settings.flushBackups();
      QCOMPARE(readAllOf(daily), successor);
    }
    QCOMPARE(readAllOf(daily), successor);
  }

  static QString beforeChangeSnapshot(const AppSettings& settings, const QDate& day = QDate::currentDate()) {
    return QDir(settings.backupDirectory())
        .filePath(QStringLiteral("before-change-%1.json").arg(day.toString(Qt::ISODate)));
  }

  static QString latestBeforeChange(const AppSettings& settings, const QDate& day = QDate::currentDate()) {
    return QDir(settings.backupDirectory())
        .filePath(QStringLiteral("before-change-%1-latest.json").arg(day.toString(Qt::ISODate)));
  }

  static void breakFile(const QString& path) {
    QFile broken(path);
    QVERIFY(broken.open(QIODevice::WriteOnly));
    QVERIFY(broken.write("{broken") > 0);
  }

  // Cleared on purpose, then new work made and deleted by mistake: the new
  // work is in the copy of the state just before that drop, even though the
  // day's fullest copy is the older, larger state. Restore tries it first.
  void todaysSnapshotKeepsWorkMadeAfterAClearOut() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto reset = scratchProfile(dir);
    QStringList files;
    for (int i = 0; i < 6; ++i) {
      files.append(dir.filePath(QStringLiteral("w%1.jpg").arg(i)));
      writeSmallFile(files.last(), QByteArray::number(i));
    }
    QString backups;
    {
      AppSettings settings;
      settings.setFavorite(files, true);
      settings.flushBackups();
      const QByteArray fullest = readAllOf(todaysSnapshot(settings));
      settings.setBackupRefreshDelay(10);
      settings.setFavorite(files, false);
      QTRY_VERIFY(!readAllOf(todaysSnapshot(settings)).contains("w5.jpg"));
      for (int i = 0; i < 4; ++i) QVERIFY(settings.createAlbum(QStringLiteral("New %1").arg(i)));
      QTRY_VERIFY(readAllOf(todaysSnapshot(settings)).contains("New 3"));
      settings.flushBackups();
      const QByteArray newWork = readAllOf(todaysSnapshot(settings));
      for (int i = 0; i < 4; ++i) settings.deleteAlbum(QStringLiteral("New %1").arg(i));
      QTRY_VERIFY(!readAllOf(todaysSnapshot(settings)).contains("New 3"));
      settings.flushBackups();
      QCOMPARE(readAllOf(beforeChangeSnapshot(settings)), fullest);
      QCOMPARE(readAllOf(latestBeforeChange(settings)), newWork);
      QVERIFY(!(QFileInfo(latestBeforeChange(settings)).permissions() &
                (QFileDevice::ReadGroup | QFileDevice::ReadOther)));
      backups = settings.backupDirectory();
    }
    const QDate today = QDate::currentDate();
    const QString daily = QDir(backups).filePath(QStringLiteral("daily-%1.json").arg(today.toString(Qt::ISODate)));
    breakFile(daily);
    damage(settingsFile(), "[library]\nsortMode=3\n[truncated\n");
    {
      AppSettings settings;
      const auto result = settings.restoreLastGoodBackup();
      QVERIFY2(result.value(QStringLiteral("ok")).toBool(), qPrintable(result.value(QStringLiteral("message")).toString()));
      QVERIFY2(result.value(QStringLiteral("message")).toString().contains(QStringLiteral("kept before a change")),
               qPrintable(result.value(QStringLiteral("message")).toString()));
      QVERIFY(settings.albumNames().contains(QStringLiteral("New 3")));
      QVERIFY(!settings.isFavorite(files.first()));
      settings.flushBackups();
    }
    // Without it, the day's fullest copy comes next, ahead of the week's.
    breakFile(daily);
    breakFile(QDir(backups).filePath(QStringLiteral("before-change-%1-latest.json").arg(today.toString(Qt::ISODate))));
    damage(settingsFile(), "[library]\nsortMode=3\n[truncated\n");
    AppSettings settings;
    const auto result = settings.restoreLastGoodBackup();
    QVERIFY2(result.value(QStringLiteral("message")).toString().contains(QStringLiteral("kept before a change")),
             qPrintable(result.value(QStringLiteral("message")).toString()));
    for (const QString& file : files) QVERIFY(settings.isFavorite(file));
  }

  // The day's first snapshot, in a session left open past midnight, is
  // checked against the newest earlier daily, so a drop late in the evening
  // keeps the fuller state too.
  void todaysFirstSnapshotIsCheckedAgainstTheDayBefore() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto reset = scratchProfile(dir);
    QStringList files;
    for (int i = 0; i < 6; ++i) {
      files.append(dir.filePath(QStringLiteral("m%1.jpg").arg(i)));
      writeSmallFile(files.last(), QByteArray::number(i));
    }
    AppSettings settings;
    settings.setFavorite(files, true);
    settings.flushBackups();
    const QByteArray evening = readAllOf(todaysSnapshot(settings));
    const QDate today = QDate::currentDate();
    // Tomorrow's first snapshot, as the date tests write it.
    settings.setBackupRefreshDelay(60000);
    settings.setBackupRefreshMaxWait(60000);
    settings.setFavorite(files, false);
    const QDate tomorrow = today.addDays(1);
    QVERIFY(settings.snapshotOrganization(tomorrow));
    QCOMPARE(readAllOf(beforeChangeSnapshot(settings, tomorrow)), evening);
    QVERIFY(!readAllOf(QDir(settings.backupDirectory())
                           .filePath(QStringLiteral("daily-%1.json").arg(tomorrow.toString(Qt::ISODate))))
                 .contains("m5.jpg"));
    // And through the scheduled path: today's daily is yesterday's now.
    QDir backups(settings.backupDirectory());
    for (const QString& name : backups.entryList({QStringLiteral("before-change-*.json")}, QDir::Files))
      QVERIFY(backups.remove(name));
    const QString yesterday = QStringLiteral("daily-%1.json").arg(today.addDays(-1).toString(Qt::ISODate));
    backups.remove(yesterday);
    QVERIFY(backups.rename(QFileInfo(todaysSnapshot(settings)).fileName(), yesterday));
    settings.setBackupRefreshDelay(10);
    settings.setBackupRefreshMaxWait(10);
    QVERIFY(settings.createAlbum(QStringLiteral("Late")));
    QTRY_VERIFY(QFileInfo::exists(todaysSnapshot(settings)));
    settings.flushBackups();
    QCOMPARE(readAllOf(beforeChangeSnapshot(settings)), evening);
  }

  // A small change refreshes today's snapshot in place and keeps nothing aside.
  void todaysSnapshotRefreshReplacesItAfterASmallChange() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto reset = scratchProfile(dir);
    QStringList files;
    for (int i = 0; i < 6; ++i) {
      files.append(dir.filePath(QStringLiteral("s%1.jpg").arg(i)));
      writeSmallFile(files.last(), QByteArray::number(i));
    }
    AppSettings settings;
    settings.setFavorite(files, true);
    settings.flushBackups();
    QVERIFY(readAllOf(todaysSnapshot(settings)).contains("s5.jpg"));
    settings.setBackupRefreshDelay(10);
    settings.setFavorite({files.last()}, false);
    QTRY_VERIFY(!readAllOf(todaysSnapshot(settings)).contains("s5.jpg"));
    settings.flushBackups();
    QVERIFY(readAllOf(todaysSnapshot(settings)).contains("s4.jpg"));
    QVERIFY(!QFileInfo::exists(beforeChangeSnapshot(settings)));
  }

  // A refresh that would leave today's snapshot far smaller (a mass untag or
  // album delete by mistake) keeps the fuller one beside it first, and later
  // drops that day never replace it with a smaller one. Copies follow the
  // dailies' seven days.
  void todaysSnapshotKeepsTheFullerOneBesideADrop() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto reset = scratchProfile(dir);
    QStringList files;
    for (int i = 0; i < 12; ++i) {
      files.append(dir.filePath(QStringLiteral("d%1.jpg").arg(i)));
      writeSmallFile(files.last(), QByteArray::number(i));
    }
    AppSettings settings;
    const QList<QString> six = files.mid(0, 6);
    settings.setFavorite(six, true);
    QVERIFY(settings.createAlbum(QStringLiteral("Morning")));
    settings.flushBackups();
    const QByteArray morning = readAllOf(todaysSnapshot(settings));
    QVERIFY(morning.contains("d5.jpg"));
    // Copies live as long as their day's daily: those from more than a week
    // ago, and one dated ahead with no daily, go with the next write.
    const QDate today = QDate::currentDate();
    for (int back = 1; back <= 9; ++back) {
      writeSmallFile(beforeChangeSnapshot(settings, today.addDays(-back)), morning);
      writeSmallFile(QDir(settings.backupDirectory())
                         .filePath(QStringLiteral("daily-%1.json").arg(today.addDays(-back).toString(Qt::ISODate))),
                     morning);
    }
    writeSmallFile(beforeChangeSnapshot(settings, today.addDays(400)), morning);

    settings.setBackupRefreshDelay(10);
    settings.setFavorite(six, false);
    settings.deleteAlbum(QStringLiteral("Morning"));
    QTRY_VERIFY(!readAllOf(todaysSnapshot(settings)).contains("d5.jpg"));
    settings.flushBackups();
    // Today's follows what is here, so the next launch does not warn about a
    // clear-out the user meant.
    QVERIFY(!readAllOf(todaysSnapshot(settings)).contains("Morning"));
    QCOMPARE(readAllOf(beforeChangeSnapshot(settings)), morning);
    QStringList expected;
    for (int back = 6; back >= 0; --back)
      expected.append(QStringLiteral("before-change-%1.json").arg(today.addDays(-back).toString(Qt::ISODate)));
    const QDir backups(settings.backupDirectory());
    QCOMPARE(backups.entryList({QStringLiteral("before-change-*.json")}, QDir::Files, QDir::Name), expected);
    QCOMPARE(backups.entryList({QStringLiteral("daily-*.json")}, QDir::Files).size(), 7);

    // A second drop from an already small state keeps the morning's copy.
    settings.setFavorite({files.at(6)}, true);
    settings.flushBackups();
    QTRY_VERIFY(readAllOf(todaysSnapshot(settings)).contains("d6.jpg"));
    const QByteArray small = readAllOf(todaysSnapshot(settings));
    settings.setFavorite({files.at(6)}, false);
    QTRY_VERIFY(!readAllOf(todaysSnapshot(settings)).contains("d6.jpg"));
    settings.flushBackups();
    QCOMPARE(readAllOf(beforeChangeSnapshot(settings)), morning);
    // The state just before this drop is kept too, as it differs.
    QCOMPARE(readAllOf(latestBeforeChange(settings)), small);

    // A fuller state later that day replaces the copy when it drops in turn.
    const QList<QString> all = files;
    settings.setFavorite(all, true);
    QTRY_VERIFY(readAllOf(todaysSnapshot(settings)).contains("d11.jpg"));
    settings.flushBackups();
    const QByteArray afternoon = readAllOf(todaysSnapshot(settings));
    settings.setFavorite(all, false);
    QTRY_VERIFY(!readAllOf(todaysSnapshot(settings)).contains("d11.jpg"));
    settings.flushBackups();
    QCOMPARE(readAllOf(beforeChangeSnapshot(settings)), afternoon);
    // That was also the latest state before a drop, so one copy holds both.
    QVERIFY(!QFileInfo::exists(latestBeforeChange(settings)));
    QVERIFY(!(QFileInfo(beforeChangeSnapshot(settings)).permissions() &
              (QFileDevice::ReadGroup | QFileDevice::ReadOther)));
  }

  // An ordinary refresh, with no drop, prunes copies whose day's daily is
  // gone, so one kept weeks ago does not outlive it.
  void todaysSnapshotPrunesCopiesWithTheirDailies() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto reset = scratchProfile(dir);
    AppSettings settings;
    QVERIFY(settings.createAlbum(QStringLiteral("Kept")));
    settings.flushBackups();
    const QDate today = QDate::currentDate();
    QVERIFY(settings.snapshotOrganization(today.addDays(-3)));
    const QByteArray copy = readAllOf(todaysSnapshot(settings));
    QStringList kept;
    for (int back : {0, 3, 2, 10, 30}) {
      for (const QString& suffix : {QString(), QStringLiteral("-latest")}) {
        const QString name =
            QStringLiteral("before-change-%1%2.json").arg(today.addDays(-back).toString(Qt::ISODate), suffix);
        writeSmallFile(QDir(settings.backupDirectory()).filePath(name), copy);
        if (back == 0 || back == 3) kept.append(name);
      }
    }
    kept.sort();
    settings.setBackupRefreshDelay(10);
    QVERIFY(settings.createAlbum(QStringLiteral("More")));
    QVERIFY(settings.backupRefreshPending());
    QTRY_VERIFY(!settings.backupRefreshPending());
    settings.flushBackups();
    QVERIFY(readAllOf(todaysSnapshot(settings)).contains("More"));
    const QDir backups(settings.backupDirectory());
    QStringList left = backups.entryList({QStringLiteral("before-change-*.json")}, QDir::Files);
    left.sort();
    QCOMPARE(left, kept);
  }

  // Without room for the copy aside, the fuller snapshot is not replaced.
  void todaysSnapshotIsNotReplacedWhenTheFullerCopyCannotBeKept() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto reset = scratchProfile(dir);
    QStringList files;
    for (int i = 0; i < 6; ++i) {
      files.append(dir.filePath(QStringLiteral("n%1.jpg").arg(i)));
      writeSmallFile(files.last(), QByteArray::number(i));
    }
    AppSettings settings;
    settings.setFavorite(files, true);
    settings.flushBackups();
    const QByteArray fuller = readAllOf(todaysSnapshot(settings));
    // A folder where the copy goes cannot be written over, even as root.
    QVERIFY(QDir().mkpath(beforeChangeSnapshot(settings) + QStringLiteral("/in-the-way")));
    settings.setBackupRefreshDelay(10);
    settings.setFavorite(files, false);
    QVERIFY(settings.backupRefreshPending());
    QTRY_VERIFY(!settings.backupRefreshPending());
    settings.flushBackups();
    QCOMPARE(readAllOf(todaysSnapshot(settings)), fuller);
  }

  // Restore reaches the copy kept before a change when today's snapshot does
  // not read, and the Restore picker opens on the backups folder.
  void restoringABackupOffersTheOneKeptBeforeAChange() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto reset = scratchProfile(dir);
    QStringList files;
    for (int i = 0; i < 6; ++i) {
      files.append(dir.filePath(QStringLiteral("r%1.jpg").arg(i)));
      writeSmallFile(files.last(), QByteArray::number(i));
    }
    QString backups;
    {
      AppSettings settings;
      settings.setFavorite(files, true);
      settings.flushBackups();
      // Cleared by mistake; the exit's refresh keeps the fuller one aside.
      settings.setFavorite(files, false);
      backups = settings.backupDirectory();
      QCOMPARE(settings.backupFolderUrl(), QUrl::fromLocalFile(backups));
    }
    const QDate today = QDate::currentDate();
    const QDir folder(backups);
    QVERIFY(folder.exists(QStringLiteral("before-change-%1.json").arg(today.toString(Qt::ISODate))));
    // Today's daily follows what was last saved, so it is what a damaged
    // launch restores first.
    damage(settingsFile(), "[library]\nsortMode=3\n[truncated\n");
    {
      AppSettings settings;
      QVERIFY(settings.canRestoreOrganization());
      const auto result = settings.restoreLastGoodBackup();
      QVERIFY2(result.value(QStringLiteral("ok")).toBool(), qPrintable(result.value(QStringLiteral("message")).toString()));
      QVERIFY(!settings.isFavorite(files.first()));
    }
    // Once today's daily does not read, the fuller copy from before the
    // change is next, ahead of the week's copy, which still reads.
    const QString weekly = folder.filePath(
        QStringLiteral("weekly-%1.json").arg(today.addDays(1 - today.dayOfWeek()).toString(Qt::ISODate)));
    QVERIFY(QFileInfo::exists(weekly));
    breakFile(folder.filePath(QStringLiteral("daily-%1.json").arg(today.toString(Qt::ISODate))));
    damage(settingsFile(), "[library]\nsortMode=3\n[truncated\n");
    AppSettings settings;
    QVERIFY(settings.canRestoreOrganization());
    const auto result = settings.restoreLastGoodBackup();
    QVERIFY2(result.value(QStringLiteral("ok")).toBool(), qPrintable(result.value(QStringLiteral("message")).toString()));
    QCOMPARE(result.value(QStringLiteral("backupDate")).toDate(), today);
    QVERIFY2(result.value(QStringLiteral("message")).toString().contains(QStringLiteral("kept before a change")),
             qPrintable(result.value(QStringLiteral("message")).toString()));
    for (const QString& file : files) QVERIFY(settings.isFavorite(file));
    QVERIFY(readAllOf(weekly).contains("omaroll.organization"));
  }

  // Organization made after the day's first snapshot is in today's snapshot
  // once it settles, and at a clean exit, so a restore brings it back.
  // A refresh that fails while the backup folder can't be written is owed
  // again and taken at exit once it can.
  void aFailedSnapshotRefreshIsRetriedAtExit() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto reset = scratchProfile(dir);
    const QString picture = dir.filePath(QStringLiteral("retry.jpg"));
    writeSmallFile(picture, "one");
    QString today;
    {
      AppSettings settings;
      QVERIFY(settings.createAlbum(QStringLiteral("Before")));
      settings.flushBackups();
      today = todaysSnapshot(settings);
      QVERIFY(readAllOf(today).contains("Before"));
      // A file where the backups folder goes can't be written through, even
      // as root (a mode change would not stop root, and the writer puts its
      // folder's own mode back anyway).
      const QString backups = settings.backupDirectory();
      QVERIFY(QDir(backups).removeRecursively());
      writeSmallFile(backups, "in the way");
      settings.setBackupRefreshDelay(10);
      settings.setFavorite({picture}, true);
      QTest::qWait(200);
      settings.flushBackups();
      QVERIFY(QFileInfo(backups).isFile());
      // Writable again before the exit.
      QVERIFY(QFile::remove(backups));
    }
    QVERIFY2(readAllOf(today).contains("retry.jpg"), qPrintable(today));
  }

  // The check compares what loaded, so albums made before it reports can't
  // hide a damaged load.
  void launchCheckComparesWhatLoadedNotLaterEdits() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto reset = scratchProfile(dir);
    QStringList files;
    for (int i = 0; i < 6; ++i) {
      files.append(dir.filePath(QStringLiteral("l%1.jpg").arg(i)));
      writeSmallFile(files.last(), QByteArray::number(i));
    }
    {
      AppSettings settings;
      settings.setFavorite(files, true);
    }
    damage(settingsFile(), "[library]\nsortMode=3\n");
    AppSettings settings;
    for (int i = 0; i < 10; ++i) QVERIFY(settings.createAlbum(QStringLiteral("New %1").arg(i)));
    settings.flushBackups();
    QVERIFY2(settings.launchWarning().contains(QStringLiteral("only 0 loaded")), qPrintable(settings.launchWarning()));
  }

  void todaysSnapshotFollowsLaterChanges() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto reset = scratchProfile(dir);
    const QString first = dir.filePath(QStringLiteral("first.jpg"));
    const QString second = dir.filePath(QStringLiteral("second.jpg"));
    writeSmallFile(first, "one");
    writeSmallFile(second, "two");
    {
      AppSettings settings;
      QVERIFY(settings.createAlbum(QStringLiteral("Morning")));
      settings.flushBackups();
      QVERIFY(readAllOf(todaysSnapshot(settings)).contains("Morning"));
      settings.setBackupRefreshDelay(20);
      settings.setFavorite({first}, true);
      QTRY_VERIFY(readAllOf(todaysSnapshot(settings)).contains("first.jpg"));
    }
    {
      // A later launch the same day; the change is taken at exit, before any
      // refresh could run.
      AppSettings settings;
      settings.flushBackups();
      QVERIFY(settings.launchWarning().isEmpty());
      settings.setRating({second}, 4);
    }
    damage(settingsFile(), "[library]\nsortMode=3\n[truncated\n");
    AppSettings settings;
    QVERIFY(settings.canRestoreOrganization());
    QVERIFY(!settings.launchWarning().isEmpty());
    const auto result = settings.restoreLastGoodBackup();
    QVERIFY2(result.value(QStringLiteral("ok")).toBool(), qPrintable(result.value(QStringLiteral("message")).toString()));
    QVERIFY(settings.albumNames().contains(QStringLiteral("Morning")));
    QVERIFY(settings.isFavorite(first));
    QCOMPARE(settings.rating(second), 4);
    QVERIFY(settings.launchWarning().isEmpty());
  }

  // A settings file that still parses but lost its organization is caught at
  // launch against today's snapshot, which it cannot replace meanwhile.
  // A header-only snapshot for today does not hide yesterday's good one: the
  // launch check skips what an import would refuse and keeps looking back.
  void launchCheckSkipsSnapshotsThatDoNotRestore() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto reset = scratchProfile(dir);
    QStringList files;
    for (int i = 0; i < 6; ++i) {
      files.append(dir.filePath(QStringLiteral("h%1.jpg").arg(i)));
      writeSmallFile(files.last(), QByteArray::number(i));
    }
    QString backups;
    {
      AppSettings settings;
      settings.setFavorite(files, true);
      settings.flushBackups();
      backups = settings.backupDirectory();
    }
    const QDate today = QDate::currentDate();
    const QDir folder(backups);
    const QString todays = folder.filePath(QStringLiteral("daily-%1.json").arg(today.toString(Qt::ISODate)));
    const QString yesterdays =
        folder.filePath(QStringLiteral("daily-%1.json").arg(today.addDays(-1).toString(Qt::ISODate)));
    QFile::remove(yesterdays);
    QVERIFY(QFile::rename(todays, yesterdays));
    {
      QFile header(todays);
      QVERIFY(header.open(QIODevice::WriteOnly));
      header.write(R"({"format": "omaroll.organization", "version": 1})");
    }
    damage(settingsFile(), "[library]\nsortMode=3\n");
    AppSettings settings;
    settings.flushBackups();
    QVERIFY2(settings.launchWarning().contains(QStringLiteral("only 0 loaded")), qPrintable(settings.launchWarning()));
    const auto result = settings.restoreLastGoodBackup();
    QVERIFY2(result.value(QStringLiteral("ok")).toBool(), qPrintable(result.value(QStringLiteral("message")).toString()));
    for (const QString& file : files) QVERIFY(settings.isFavorite(file));
  }

  void launchWarnsWhenOrganizationLoadsIncomplete() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto reset = scratchProfile(dir);
    QStringList files;
    for (int i = 0; i < 6; ++i) {
      files.append(dir.filePath(QStringLiteral("p%1.jpg").arg(i)));
      writeSmallFile(files.last(), QByteArray::number(i));
    }
    {
      AppSettings settings;
      settings.setFavorite(files, true);
      QVERIFY(settings.createAlbum(QStringLiteral("Trip")));
    }
    const QString ini = settingsFile();
    // Cut off before the organization keys, and wholly empty.
    for (const QByteArray& cut : {QByteArray("[library]\nsortMode=3\n"), QByteArray()}) {
      damage(ini, cut);
      {
        AppSettings settings;
        settings.flushBackups();
        QVERIFY2(settings.launchWarning().contains(QStringLiteral("only 0 loaded")),
                 qPrintable(settings.launchWarning()));
        QVERIFY(settings.canRestoreOrganization());
        QVERIFY(settings.organizationError().isEmpty());
        // Work done before answering is saved but not snapshotted over the backup.
        const QByteArray snapshot = readAllOf(todaysSnapshot(settings));
        settings.setFavorite({files.first()}, true);
        settings.flushBackups();
        QCOMPARE(readAllOf(todaysSnapshot(settings)), snapshot);
      }
      // Still incomplete next launch, so it asks again.
      AppSettings settings;
      settings.flushBackups();
      QVERIFY(!settings.launchWarning().isEmpty());
      const auto result = settings.restoreLastGoodBackup();
      QVERIFY2(result.value(QStringLiteral("ok")).toBool(), qPrintable(result.value(QStringLiteral("message")).toString()));
      for (const QString& file : files) QVERIFY(settings.isFavorite(file));
      QVERIFY(settings.albumNames().contains(QStringLiteral("Trip")));
      QVERIFY(settings.launchWarning().isEmpty());
      QVERIFY(!settings.canRestoreOrganization());
    }
  }

  // After a few days away the newest snapshot of the week is the one to check
  // against, not only today's and yesterday's.
  void launchChecksTheNewestSnapshotOfTheWeek() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto reset = scratchProfile(dir);
    const QString file = dir.filePath(QStringLiteral("away.jpg"));
    writeSmallFile(file, "away");
    QString backups;
    {
      AppSettings settings;
      settings.setFavorite({file}, true);
      QVERIFY(settings.createAlbum(QStringLiteral("Before the trip")));
      settings.flushBackups();
      backups = settings.backupDirectory();
    }
    const QDate today = QDate::currentDate();
    QDir folder(backups);
    const QString daily = QStringLiteral("daily-%1.json");
    QVERIFY(folder.rename(daily.arg(today.toString(Qt::ISODate)),
                          daily.arg(today.addDays(-3).toString(Qt::ISODate))));
    damage(settingsFile(), "[library]\nsortMode=3\n");
    AppSettings settings;
    settings.flushBackups();
    QVERIFY2(settings.launchWarning().contains(QStringLiteral("the backup from")),
             qPrintable(settings.launchWarning()));
    const auto result = settings.restoreLastGoodBackup();
    QVERIFY2(result.value(QStringLiteral("ok")).toBool(), qPrintable(result.value(QStringLiteral("message")).toString()));
    QVERIFY(settings.isFavorite(file));
    QVERIFY(settings.albumNames().contains(QStringLiteral("Before the trip")));
  }

  // Keeping what loaded keeps the fuller snapshot as a before-restore copy and
  // does not ask again.
  void keepingIncompleteOrganizationKeepsTheSnapshotAndStopsAsking() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto reset = scratchProfile(dir);
    QStringList files;
    for (int i = 0; i < 6; ++i) {
      files.append(dir.filePath(QStringLiteral("k%1.jpg").arg(i)));
      writeSmallFile(files.last(), QByteArray::number(i));
    }
    {
      AppSettings settings;
      settings.setFavorite(files, true);
    }
    damage(settingsFile(), "[library]\nsortMode=3\n");
    {
      AppSettings settings;
      settings.flushBackups();
      QVERIFY(!settings.launchWarning().isEmpty());
      QSignalSpy warning(&settings, &AppSettings::launchWarningChanged);
      // Without room for the copy aside, the fuller backup is not replaced.
      const QString backupFolder = settings.backupDirectory();
      const QByteArray fuller = readAllOf(todaysSnapshot(settings));
      QVERIFY(QFile::setPermissions(backupFolder, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
      {
        const auto unlock = qScopeGuard([&] {
          QFile::setPermissions(backupFolder, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        });
        if (QFile probe(backupFolder + QStringLiteral("/probe")); !probe.open(QIODevice::WriteOnly)) {
          QVERIFY(!settings.keepCurrentOrganization().isEmpty());
          QVERIFY(!settings.launchWarning().isEmpty());
          QVERIFY(settings.canRestoreOrganization());
          QCOMPARE(warning.size(), 0);
        } else {
          probe.remove();
        }
      }
      settings.flushBackups();
      QCOMPARE(readAllOf(todaysSnapshot(settings)), fuller);
      QVERIFY(settings.keepCurrentOrganization().isEmpty());
      QCOMPARE(warning.size(), 1);
      QVERIFY(settings.launchWarning().isEmpty());
      QVERIFY(!settings.canRestoreOrganization());
      settings.flushBackups();
      QVERIFY(!readAllOf(todaysSnapshot(settings)).contains("k0.jpg"));
      bool kept = false;
      const QDir backups(settings.backupDirectory());
      for (const QString& name : backups.entryList({QStringLiteral("before-restore-*.json")}, QDir::Files))
        kept = kept || readAllOf(backups.filePath(name)).contains("k5.jpg");
      QVERIFY(kept);
    }
    AppSettings settings;
    settings.flushBackups();
    QVERIFY(settings.launchWarning().isEmpty());
  }

  // A new library, and one the user emptied on purpose, are not warned about.
  void launchDoesNotWarnAboutARealEmptyLibrary() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto reset = scratchProfile(dir);
    QStringList files;
    for (int i = 0; i < 6; ++i) {
      files.append(dir.filePath(QStringLiteral("e%1.jpg").arg(i)));
      writeSmallFile(files.last(), QByteArray::number(i));
    }
    {
      AppSettings settings;
      settings.flushBackups();
      QVERIFY(settings.launchWarning().isEmpty());
      QVERIFY(!settings.canRestoreOrganization());
      settings.setFavorite(files, true);
    }
    {
      AppSettings settings;
      settings.flushBackups();
      QVERIFY(settings.launchWarning().isEmpty());
      settings.setFavorite(files, false);
    }
    AppSettings settings;
    settings.flushBackups();
    QVERIFY(settings.launchWarning().isEmpty());
    QVERIFY(!settings.canRestoreOrganization());
  }

  // A morning snapshot, then a backup the user restores on purpose, then the
  // settings file is damaged. Recovery brings back the import, not the
  // morning's state or the before-restore copy of it.
  void restoringABackupKeepsAnImportTheUserChose() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto reset = scratchProfile(dir);
    {
      AppSettings settings;
      QVERIFY(settings.createAlbum(QStringLiteral("Before import")));
      QVERIFY(settings.snapshotOrganization());
      QVERIFY(settings.createAlbum(QStringLiteral("Chosen")));
      const QString chosen = dir.filePath(QStringLiteral("chosen.json"));
      QVERIFY(settings.exportOrganization(chosen).value(QStringLiteral("ok")).toBool());
      settings.deleteAlbum(QStringLiteral("Chosen"));
      QCOMPARE(settings.albumNames(), QStringList{QStringLiteral("Before import")});
      QVERIFY(settings.importOrganization(chosen).value(QStringLiteral("ok")).toBool());
      QVERIFY(settings.albumNames().contains(QStringLiteral("Chosen")));
    }
    damage(settingsFile(), "[library]\nsortMode=3\n[truncated\n");
    AppSettings settings;
    QVERIFY(settings.canRestoreOrganization());
    const auto result = settings.restoreLastGoodBackup();
    QVERIFY2(result.value(QStringLiteral("ok")).toBool(), qPrintable(result.value(QStringLiteral("message")).toString()));
    QVERIFY(settings.albumNames().contains(QStringLiteral("Chosen")));
    const QString day = QLocale().toString(QDate::currentDate(), QStringLiteral("d MMMM yyyy"));
    QVERIFY2(result.value(QStringLiteral("message")).toString().endsWith(QStringLiteral(" from the backup of ") + day),
             qPrintable(result.value(QStringLiteral("message")).toString()));

    // With no daily or weekly snapshot left, the newest before-restore copy is
    // the only option, and it is used.
    QDir backups(settings.backupDirectory());
    settings.flushBackups();
    for (const QString& name : backups.entryList({QStringLiteral("daily-*.json"), QStringLiteral("weekly-*.json")}, QDir::Files))
      QVERIFY(backups.remove(name));
    QVERIFY(settings.createAlbum(QStringLiteral("Later")));
    QVERIFY(settings.importOrganization(dir.filePath(QStringLiteral("chosen.json"))).value(QStringLiteral("ok")).toBool());
    settings.flushBackups();
    for (const QString& name : backups.entryList({QStringLiteral("daily-*.json"), QStringLiteral("weekly-*.json")}, QDir::Files))
      QVERIFY(backups.remove(name));
    QVERIFY(settings.restoreLastGoodBackup().value(QStringLiteral("ok")).toBool());
    QVERIFY(settings.albumNames().contains(QStringLiteral("Later")));
  }

  // Copies kept moments apart can share a file time, and a copy or a sync can
  // change it. The copy kept last is still the one restored.
  void theLastBeforeRestoreCopyIsUsedWhateverItsFileTime() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto reset = scratchProfile(dir);
    AppSettings settings;
    QVERIFY(settings.createAlbum(QStringLiteral("First")));
    QVERIFY(settings.snapshotOrganization(QDate::currentDate(), true));
    QVERIFY(settings.createAlbum(QStringLiteral("Second")));
    QVERIFY(settings.snapshotOrganization(QDate::currentDate(), true));
    settings.flushBackups();
    QDir backups(settings.backupDirectory());
    const QStringList kept = backups.entryList({QStringLiteral("before-restore-*.json")}, QDir::Files);
    QCOMPARE(kept.size(), 2);
    // The last copy gets the older file time.
    const QDateTime earlier = QDateTime::currentDateTimeUtc().addSecs(-60);
    for (const QString& name : kept) {
      QFile file(backups.filePath(name));
      QVERIFY(file.open(QIODevice::ReadWrite));
      const bool last = file.readAll().contains("Second");
      QVERIFY(file.setFileTime(last ? earlier : earlier.addSecs(30), QFileDevice::FileModificationTime));
    }
    // Only the before-restore copies are left, and the first holds no Second.
    for (const QString& name : backups.entryList({QStringLiteral("daily-*.json"), QStringLiteral("weekly-*.json"),
                                                  QStringLiteral("before-change-*.json")}, QDir::Files))
      QVERIFY(backups.remove(name));
    QVERIFY(settings.restoreLastGoodBackup().value(QStringLiteral("ok")).toBool());
    QVERIFY(settings.albumNames().contains(QStringLiteral("Second")));
  }

  // Snapshots written while the clock ran ahead must not push out today's,
  // and they are the first to go as real days pass.
  void organizationSnapshotsFromAClockThatRanAheadAgeOutFirst() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto reset = scratchProfile(dir);
    AppSettings settings;
    QVERIFY(settings.createAlbum(QStringLiteral("Kept")));
    settings.flushBackups();
    QDir backups(settings.backupDirectory());
    for (const QString& name : backups.entryList(QDir::Files)) QVERIFY(backups.remove(name));
    const QDate today = QDate::currentDate();
    for (int day = 1; day <= 8; ++day) QVERIFY(settings.snapshotOrganization(today.addDays(400 + 7 * day)));
    QVERIFY(settings.snapshotOrganization(today));
    const QString daily = QStringLiteral("daily-%1.json").arg(today.toString(Qt::ISODate));
    const QString weekly = QStringLiteral("weekly-%1.json").arg(today.addDays(1 - today.dayOfWeek()).toString(Qt::ISODate));
    QVERIFY(backups.exists(daily));
    QVERIFY(backups.exists(weekly));
    for (int day = 1; day < 7; ++day) QVERIFY(settings.snapshotOrganization(today.addDays(day)));
    QStringList expected;
    for (int day = 0; day < 7; ++day) expected.append(QStringLiteral("daily-%1.json").arg(today.addDays(day).toString(Qt::ISODate)));
    QCOMPARE(backups.entryList({QStringLiteral("daily-*.json")}, QDir::Files, QDir::Name), expected);
    QVERIFY(backups.exists(weekly));
  }

  // The migration drops entries for files that are missing right now, so it
  // runs only once the settings file it reads has been copied, and the legacy
  // map stays until then.
  void resumeMigrationWaitsForACopyOfTheLegacySettings() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto reset = scratchProfile(dir);
    const QString first = dir.filePath(QStringLiteral("a.mp4"));
    const QString second = dir.filePath(QStringLiteral("b.mp4"));
    for (const QString& path : {first, second}) writeSmallFile(path, "video");
    {
      QSettings stored(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("omaroll"), QStringLiteral("omaroll"));
      stored.setValue(QStringLiteral("playback/positions"), QVariantMap{{first, 12000}});
    }
    // No backups folder can be made under a regular file.
    const QString blocked = dir.filePath(QStringLiteral("blocked"));
    writeSmallFile(blocked, "not a folder");
    qputenv("XDG_DATA_HOME", blocked.toUtf8());
    {
      AppSettings settings;
      QCOMPARE(settings.videoPosition(first), 0);
      settings.setVideoPosition(second, 34000);
    }
    {
      QSettings stored(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("omaroll"), QStringLiteral("omaroll"));
      QVERIFY(stored.contains(QStringLiteral("playback/positions")));
    }
    qputenv("XDG_DATA_HOME", dir.filePath(QStringLiteral("data")).toUtf8());
    {
      AppSettings settings;
      QCOMPARE(settings.videoPosition(first), 12000);
      QCOMPARE(settings.videoPosition(second), 34000);
      const QDir backups(settings.backupDirectory());
      QCOMPARE(backups.entryList({QStringLiteral("settings-before-resume-migration-*.ini")}, QDir::Files).size(), 1);
    }
    QSettings stored(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("omaroll"), QStringLiteral("omaroll"));
    QVERIFY(!stored.contains(QStringLiteral("playback/positions")));
    QCOMPARE(stored.value(QStringLiteral("playback/positionRecencyV2")).toStringList(),
             QStringList({FileVersion::key(second), FileVersion::key(first)}));
  }

  // Repairing a damaged file first keeps the organization it still held, and
  // a disk that fills up mid-repair leaves the damaged file in place.
  void repairingDamagedSettingsKeepsWhatWasReadableAndSurvivesAFullDisk() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto reset = scratchProfile(dir);
    const QString ini = settingsFile();
    // Room for the damaged copy and the before-restore backup of what it
    // still holds, not for the rebuilt settings file with every album.
    constexpr rlim_t limit = 4096;
    {
      AppSettings settings;
      for (int i = 0; i < 200; ++i)
        QVERIFY(settings.createAlbum(QStringLiteral("Album %1 with a name long enough to take room").arg(i)));
      // Today's snapshot was taken at the first save; take it again with every album.
      settings.flushBackups();
      QDir backups(settings.backupDirectory());
      for (const QString& name : backups.entryList(QDir::Files)) QVERIFY(backups.remove(name));
      QVERIFY(settings.snapshotOrganization());
    }
    QVERIFY(QFileInfo(ini).size() > qint64(limit));
    const QByteArray bad("[library]\nfavorites=/remember.bmp\n[truncated\n");
    damage(ini, bad);
    AppSettings settings;
    QVERIFY(settings.canRestoreOrganization());
    QVERIFY(settings.isFavorite(QStringLiteral("/remember.bmp")));
    QDir backups(settings.backupDirectory());
    const QStringList before = backups.entryList({QStringLiteral("before-restore-*.json")}, QDir::Files);
    {
      const auto oldHandler = signal(SIGXFSZ, SIG_IGN);
      rlimit old{};
      QCOMPARE(getrlimit(RLIMIT_FSIZE, &old), 0);
      rlimit small = old;
      small.rlim_cur = limit;
      QCOMPARE(setrlimit(RLIMIT_FSIZE, &small), 0);
      const auto lift = qScopeGuard([&] {
        setrlimit(RLIMIT_FSIZE, &old);
        signal(SIGXFSZ, oldHandler);
      });
      const auto result = settings.restoreLastGoodBackup();
      QVERIFY(!result.value(QStringLiteral("ok")).toBool());
      QVERIFY(result.value(QStringLiteral("saveFailed")).toBool());
    }
    {
      QFile file(ini);
      QVERIFY(file.open(QIODevice::ReadOnly));
      QCOMPARE(file.readAll(), bad);
    }
    QVERIFY(settings.canRestoreOrganization());
    QVERIFY(settings.isFavorite(QStringLiteral("/remember.bmp")));
    QVERIFY(QDir(QFileInfo(ini).absolutePath()).entryList({QStringLiteral("*.restore-*")}, QDir::Files).isEmpty());

    const auto result = settings.restoreLastGoodBackup();
    QVERIFY2(result.value(QStringLiteral("ok")).toBool(), qPrintable(result.value(QStringLiteral("message")).toString()));
    QCOMPARE(settings.albumNames().size(), 200);
    QVERIFY(!settings.canRestoreOrganization());
    // The favourite that was still readable went into a before-restore copy.
    bool kept = false;
    for (const QString& name : backups.entryList({QStringLiteral("before-restore-*.json")}, QDir::Files)) {
      if (before.contains(name)) continue;
      QFile file(backups.filePath(name));
      QVERIFY(file.open(QIODevice::ReadOnly));
      kept = kept || file.readAll().contains("/remember.bmp");
    }
    QVERIFY(kept);
    QVERIFY(QDir(QFileInfo(ini).absolutePath()).entryList({QStringLiteral("*.restore-*")}, QDir::Files).isEmpty());
    AppSettings restarted;
    QCOMPARE(restarted.albumNames().size(), 200);
    QVERIFY(restarted.organizationError().isEmpty());
  }

  void damagedSettingsArePreservedWhenOrganizationCannotSave() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       dir.filePath(QStringLiteral("profile")));
    const auto restoreProfile = qScopeGuard([this] {
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
    QString ini;
    {
      QSettings stored(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("omaroll"), QStringLiteral("omaroll"));
      ini = stored.fileName();
    }
    QVERIFY(QDir().mkpath(QFileInfo(ini).absolutePath()));
    QFile file(ini);
    QVERIFY(file.open(QIODevice::WriteOnly));
    const QByteArray damaged("[library]\nfavorites=/remember.bmp\n[truncated\n");
    QCOMPARE(file.write(damaged), qint64(damaged.size()));
    file.close();
    {
      AppSettings settings;
      QVERIFY(!settings.organizationError().isEmpty());
      QVERIFY(!settings.createAlbum(QStringLiteral("Cannot overwrite")));
      settings.setFavorite({QStringLiteral("/new.bmp")}, true);
      QVERIFY(!settings.organizationError().isEmpty());
    }
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), damaged);
  }

  void restoreAndRelocationInvalidateMarksUndo() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       dir.filePath(QStringLiteral("profile")));
    const auto restoreProfile = qScopeGuard([this] {
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
    const QString original = dir.filePath(QStringLiteral("original.bmp"));
    const QString moved = dir.filePath(QStringLiteral("moved.bmp"));
    QFile file(original);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("member");
    file.close();
    AppSettings settings;
    settings.setFavorite({original}, true);
    const QString backup = dir.filePath(QStringLiteral("backup.json"));
    QVERIFY(settings.exportOrganization(backup).value(QStringLiteral("ok")).toBool());
    settings.setRating({original}, 4);
    QVERIFY(settings.canUndo());
    QVERIFY(settings.importOrganization(backup).value(QStringLiteral("ok")).toBool());
    QVERIFY(!settings.canUndo());
    settings.undo();
    QVERIFY(settings.isFavorite(original));
    QCOMPARE(settings.rating(original), 0);
    settings.setRating({original}, 3);
    QVERIFY(QFile::rename(original, moved));
    settings.relocatePath(original, moved);
    QVERIFY(!settings.canUndo());
    settings.undo();
    QVERIFY(settings.isFavorite(moved));
    QVERIFY(!settings.isFavorite(original));
    QCOMPARE(settings.rating(moved), 3);
    settings.setCaption(moved, QStringLiteral("Moved"));
    QVERIFY(QFile::rename(moved, original));
    const auto records = CaptureScanner::scan({{dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video}});
    settings.reconcileMarks(records);
    QVERIFY(!settings.canUndo());
    QCOMPARE(settings.caption(original), QStringLiteral("Moved"));
  }

  void collectionEditsAndReusedInodesKeepMembershipSafe() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       dir.filePath(QStringLiteral("profile")));
    const auto restoreProfile = qScopeGuard([this] {
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
    const QString path = dir.filePath(QStringLiteral("original.bmp"));
    const QString other = dir.filePath(QStringLiteral("other.bmp"));
    const auto write = [](const QString& name, const QByteArray& bytes) {
      QFile file(name);
      return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
    };
    const auto scan = [&] {
      return CaptureScanner::scan({{dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video}});
    };
    QVERIFY(write(path, QByteArray(100, 'a')));
    AppSettings settings;
    QVERIFY(settings.createAlbum(QStringLiteral("Album")));
    QVERIFY(settings.addToAlbum(QStringLiteral("Album"), {path}));
    QVERIFY(settings.createTag(QStringLiteral("Tag")));
    QVERIFY(settings.addTag(QStringLiteral("Tag"), {path}));
    QVERIFY(write(path, QByteArray(200, 'b'))); // Same inode, in-place external save.
    settings.reconcileAlbums(scan());
    settings.reconcileTags(scan());
    QCOMPARE(settings.albumPaths(QStringLiteral("Album")), QStringList{path});
    QCOMPARE(settings.tagPaths(QStringLiteral("Tag")), QStringList{path});
    AppSettings reloaded;
    QCOMPARE(reloaded.albumPaths(QStringLiteral("Album")), QStringList{path});
    QCOMPARE(reloaded.tagPaths(QStringLiteral("Tag")), QStringList{path});
    CaptureRecord reused = scan().first();
    QVERIFY(write(other, QByteArray(200, 'c')));
    QVERIFY(QFile::remove(path));
    reused.path = other;
    settings.reconcileAlbums({reused});
    settings.reconcileTags({reused});
    QVERIFY(settings.albumPaths(QStringLiteral("Album")).isEmpty());
    QVERIFY(settings.tagPaths(QStringLiteral("Tag")).isEmpty());
    QCOMPARE(settings.albumItemCount(QStringLiteral("Album")), 1);
    // Same-path replacement with different bytes is uncertain, not a match.
    QVERIFY(write(path, QByteArray(200, 'd')));
    settings.reconcileAlbums(scan());
    settings.reconcileTags(scan());
    QVERIFY(settings.albumPaths(QStringLiteral("Album")).isEmpty());
    QVERIFY(settings.tagPaths(QStringLiteral("Tag")).isEmpty());
  }

  void atomicSavesKeepAlbumAndTagMembership() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       dir.filePath(QStringLiteral("profile")));
    const auto restoreProfile = qScopeGuard([this] {
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
    const QString path = dir.filePath(QStringLiteral("original.bmp"));
    const QString copy = dir.filePath(QStringLiteral("copy.bmp"));
    const QString aside = dir.filePath(QStringLiteral("aside.bmp"));
    const auto write = [](const QString& name, const QByteArray& bytes) {
      QFile file(name);
      return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
    };
    // What Pinta, GIMP and exiftool do: a new file, renamed over the old one.
    const auto saveOver = [&](const QString& name, const QByteArray& bytes) {
      const QString staged = dir.filePath(QStringLiteral(".staged-save"));
      return write(staged, bytes) &&
             ::rename(QFile::encodeName(staged).constData(), QFile::encodeName(name).constData()) == 0;
    };
    const auto inode = [](const QString& name) {
      struct stat status {};
      return ::stat(QFile::encodeName(name).constData(), &status) == 0 ? quint64(status.st_ino) : 0;
    };
    const auto scan = [&] {
      return CaptureScanner::scan({{dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video}});
    };
    const auto reconcile = [&](AppSettings& settings) {
      settings.reconcileAlbums(scan());
      settings.reconcileTags(scan());
    };
    QVERIFY(write(path, QByteArray(100, 'a')));
    AppSettings settings;
    QVERIFY(settings.createAlbum(QStringLiteral("Album")));
    QVERIFY(settings.addToAlbum(QStringLiteral("Album"), {path}));
    QVERIFY(settings.createTag(QStringLiteral("Tag")));
    QVERIFY(settings.addTag(QStringLiteral("Tag"), {path}));
    reconcile(settings);

    const quint64 before = inode(path);
    QVERIFY(saveOver(path, QByteArray(200, 'b')));
    QVERIFY(inode(path) != before);
    reconcile(settings);
    QCOMPARE(settings.albumPaths(QStringLiteral("Album")), QStringList{path});
    QCOMPARE(settings.tagPaths(QStringLiteral("Tag")), QStringList{path});
    // The new file's identity is what is stored, so a restart finds it.
    {
      AppSettings reloaded;
      QCOMPARE(reloaded.albumPaths(QStringLiteral("Album")), QStringList{path});
      QCOMPARE(reloaded.tagPaths(QStringLiteral("Tag")), QStringList{path});
    }

    // A copy kept beside it before the edit does not turn the edit into a swap.
    QVERIFY(QFile::copy(path, copy));
    reconcile(settings);
    QVERIFY(saveOver(path, QByteArray(300, 'c')));
    reconcile(settings);
    QCOMPARE(settings.albumPaths(QStringLiteral("Album")), QStringList{path});
    QCOMPARE(settings.tagPaths(QStringLiteral("Tag")), QStringList{path});

    // The member moved to another name and a different file took its path:
    // the two were swapped, and the path is not the member any more.
    QVERIFY(QFile::rename(path, aside));
    QVERIFY(saveOver(path, QByteArray(400, 'd')));
    reconcile(settings);
    QVERIFY(!settings.albumPaths(QStringLiteral("Album")).contains(path));
    QVERIFY(!settings.tagPaths(QStringLiteral("Tag")).contains(path));
    QCOMPARE(settings.albumItemCount(QStringLiteral("Album")), 1);
  }

  // The member moved, and the scan saw it at its new name, but it cannot be
  // read by the time it is checked: the file now at the old path may be a
  // different picture, so it does not take the member's place.
  void aMovedMemberThatCannotBeReadDoesNotLetAReplacementIn() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       dir.filePath(QStringLiteral("profile")));
    const auto restoreProfile = qScopeGuard([this] {
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
    const QString path = dir.filePath(QStringLiteral("original.bmp"));
    const QString aside = dir.filePath(QStringLiteral("aside.bmp"));
    const auto write = [](const QString& name, const QByteArray& bytes) {
      QFile file(name);
      return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
    };
    const auto scan = [&] {
      return CaptureScanner::scan({{dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video}});
    };
    QVERIFY(write(path, QByteArray(100, 'a')));
    AppSettings settings;
    QVERIFY(settings.createAlbum(QStringLiteral("Album")));
    QVERIFY(settings.addToAlbum(QStringLiteral("Album"), {path}));
    QVERIFY(settings.createTag(QStringLiteral("Tag")));
    QVERIFY(settings.addTag(QStringLiteral("Tag"), {path}));
    settings.reconcileAlbums(scan());
    settings.reconcileTags(scan());

    QVERIFY(QFile::rename(path, aside));
    QVERIFY(write(path, QByteArray(400, 'd')));
    const auto records = scan();
    QVERIFY(QFile::remove(aside));
    settings.reconcileAlbums(records);
    settings.reconcileTags(records);
    QVERIFY(!settings.albumPaths(QStringLiteral("Album")).contains(path));
    QVERIFY(!settings.tagPaths(QStringLiteral("Tag")).contains(path));
    QCOMPARE(settings.albumItemCount(QStringLiteral("Album")), 1);
  }

  void unchangedCollectionsDoNotReadFingerprints() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       dir.filePath(QStringLiteral("profile")));
    const auto restoreProfile = qScopeGuard([this] {
      AppSettings::s_fingerprintReadPaths = nullptr;
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
    QStringList paths;
    QVariantList entries;
    const QByteArray bytes(200, 'a');
    for (int index = 0; index < 8; ++index) {
      const QString path = dir.filePath(QStringLiteral("member-%1.bmp").arg(index));
      QFile file(path);
      QVERIFY(file.open(QIODevice::WriteOnly));
      QCOMPARE(file.write(bytes), qint64(bytes.size()));
      file.close();
      paths.append(path);
      struct stat status {};
      QVERIFY(::stat(QFile::encodeName(path).constData(), &status) == 0);
      QCryptographicHash hash(QCryptographicHash::Sha256);
      hash.addData(QByteArray::number(bytes.size()));
      hash.addData(bytes);
      entries.append(QVariantMap{
          {QStringLiteral("path"), path},
          {QStringLiteral("bytes"), bytes.size()},
          {QStringLiteral("modified"), QFileInfo(path).lastModified().toMSecsSinceEpoch()},
          {QStringLiteral("fingerprint"), hash.result()},
          {QStringLiteral("device"), QString::number(status.st_dev)},
          {QStringLiteral("inode"), QString::number(status.st_ino)}});
    }
    // Seed persisted members without warming identityFor's per-process cache.
    QSettings stored(QSettings::IniFormat, QSettings::UserScope,
                     QStringLiteral("omaroll"), QStringLiteral("omaroll"));
    stored.setValue(QStringLiteral("library/albums"),
                    QVariantMap{{QStringLiteral("Album"), entries}});
    stored.setValue(QStringLiteral("library/tags"),
                    QVariantMap{{QStringLiteral("Tag"), entries}});
    stored.sync();
    QCOMPARE(stored.status(), QSettings::NoError);
    QStringList fingerprintReads;
    AppSettings::s_fingerprintReadPaths = &fingerprintReads;
    AppSettings settings;
    QCOMPARE(fingerprintReads.size(), 0);
    QCOMPARE(settings.albumPaths(QStringLiteral("Album")), paths);
    QCOMPARE(settings.tagPaths(QStringLiteral("Tag")), paths);
    const auto scan = [&] {
      return CaptureScanner::scan({{dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video}});
    };
    const auto records = scan();
    QCOMPARE(records.size(), paths.size());
    for (int reconcile = 0; reconcile < 2; ++reconcile) {
      settings.reconcileAlbums(records);
      settings.reconcileTags(records);
      QCOMPARE(fingerprintReads.size(), 0);
    }
    QFile edited(paths.first());
    QVERIFY(edited.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(edited.write(QByteArray(300, 'b')), qint64(300));
    edited.close();
    const auto changed = scan();
    settings.reconcileAlbums(changed);
    settings.reconcileTags(changed);
    QCOMPARE(fingerprintReads, QStringList{paths.first()});
    QCOMPARE(settings.albumPaths(QStringLiteral("Album")), paths);
    QCOMPARE(settings.tagPaths(QStringLiteral("Tag")), paths);
    settings.reconcileAlbums(changed);
    settings.reconcileTags(changed);
    QCOMPARE(fingerprintReads, QStringList{paths.first()});
  }

  void collectionFingerprintsRefreshAfterSizeEditsWithPreservedTime() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       dir.filePath(QStringLiteral("profile")));
    const auto restoreProfile = qScopeGuard([this] {
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
    const QString original = dir.filePath(QStringLiteral("original.bmp"));
    const QString moved = dir.filePath(QStringLiteral("moved.bmp"));
    QFile file(original);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(QByteArray(200, 'a')), qint64(200));
    file.close();
    AppSettings settings;
    QVERIFY(settings.createAlbum(QStringLiteral("Album")));
    QVERIFY(settings.addToAlbum(QStringLiteral("Album"), {original}));
    QVERIFY(settings.createTag(QStringLiteral("Tag")));
    QVERIFY(settings.addTag(QStringLiteral("Tag"), {original}));
    struct stat before {};
    QVERIFY(::stat(QFile::encodeName(original).constData(), &before) == 0);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(file.write(QByteArray(300, 'b')), qint64(300));
    file.close();
    const struct timespec times[] = {before.st_atim, before.st_mtim};
    QVERIFY(::utimensat(AT_FDCWD, QFile::encodeName(original).constData(), times, 0) == 0);
    const auto scan = [&] {
      return CaptureScanner::scan({{dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video}});
    };
    settings.reconcileAlbums(scan());
    settings.reconcileTags(scan());
    // The size change refreshes the fingerprint even with preserved mtime,
    // so a later copy/remove move can find the edited content on a new inode.
    QVERIFY(QFile::copy(original, moved));
    QVERIFY(QFile::remove(original));
    settings.reconcileAlbums(scan());
    settings.reconcileTags(scan());
    QCOMPARE(settings.albumPaths(QStringLiteral("Album")), QStringList{moved});
    QCOMPARE(settings.tagPaths(QStringLiteral("Tag")), QStringList{moved});
  }

  void disconnectedAndExcludedMembersDoNotFollowCopies() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       dir.filePath(QStringLiteral("profile")));
    const auto restoreProfile = qScopeGuard([this] {
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
    const QString root = dir.filePath(QStringLiteral("mounted"));
    const QString offline = dir.filePath(QStringLiteral("offline"));
    QVERIFY(QDir().mkpath(root));
    const QString path = root + QStringLiteral("/original.bmp");
    const QString copy = dir.filePath(QStringLiteral("copy.bmp"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("member");
    file.close();
    QVERIFY(QFile::copy(path, copy));
    const auto all = CaptureScanner::scan({{dir.path(), 2, CaptureRecord::Picture, CaptureRecord::Video}});
    CaptureRecord duplicate;
    for (const auto& record : all) if (record.path == copy) duplicate = record;
    QVERIFY(!duplicate.path.isEmpty());
    AppSettings settings;
    settings.setFavorite({path}, true);
    settings.setCaption(path, QStringLiteral("Original caption"));
    settings.setCaption(copy, QStringLiteral("Copy caption"));
    QVERIFY(settings.createAlbum(QStringLiteral("Album")));
    QVERIFY(settings.addToAlbum(QStringLiteral("Album"), {path}));
    QVERIFY(settings.createTag(QStringLiteral("Tag")));
    QVERIFY(settings.addTag(QStringLiteral("Tag"), {path}));
    for (int disconnected = 0; disconnected < 2; ++disconnected) {
      if (disconnected) QVERIFY(QDir().rename(root, offline));
      settings.reconcileMarks({duplicate});
      settings.reconcileAlbums({duplicate});
      settings.reconcileTags({duplicate});
      QVERIFY(settings.isFavorite(path));
      QVERIFY(!settings.isFavorite(copy));
      QCOMPARE(settings.caption(path), QStringLiteral("Original caption"));
      QCOMPARE(settings.caption(copy), QStringLiteral("Copy caption"));
      QVERIFY(settings.albumPaths(QStringLiteral("Album")).isEmpty());
      QVERIFY(settings.tagPaths(QStringLiteral("Tag")).isEmpty());
    }
    // A real unmount can leave an empty readable mountpoint behind. Model
    // the remembered member's device differing from that host directory.
    QVERIFY(QDir().mkpath(root));
    struct stat parent {};
    QVERIFY(::stat(QFile::encodeName(root).constData(), &parent) == 0);
    QSettings stored(QSettings::IniFormat, QSettings::UserScope,
                     QStringLiteral("omaroll"), QStringLiteral("omaroll"));
    for (const QString& key : {QStringLiteral("library/albums"), QStringLiteral("library/tags")}) {
      QVariantMap collections = stored.value(key).toMap();
      for (auto collection = collections.begin(); collection != collections.end(); ++collection) {
        QVariantList entries = collection.value().toList();
        for (QVariant& entry : entries) {
          QVariantMap row = entry.toMap();
          row.insert(QStringLiteral("device"), QString::number(quint64(parent.st_dev) + 1));
          entry = row;
        }
        collection.value() = entries;
      }
      stored.setValue(key, collections);
    }
    QVariantMap identities = stored.value(QStringLiteral("library/markIdentities")).toMap();
    QVariantMap identity = identities.value(path).toMap();
    identity.insert(QStringLiteral("device"), QString::number(quint64(parent.st_dev) + 1));
    identities.insert(path, identity);
    stored.setValue(QStringLiteral("library/markIdentities"), identities);
    stored.sync();
    {
      AppSettings disconnected;
      disconnected.reconcileMarks({duplicate});
      disconnected.reconcileAlbums({duplicate});
      disconnected.reconcileTags({duplicate});
      QVERIFY(disconnected.isFavorite(path));
      QVERIFY(!disconnected.isFavorite(copy));
      QCOMPARE(disconnected.caption(path), QStringLiteral("Original caption"));
      QVERIFY(disconnected.albumPaths(QStringLiteral("Album")).isEmpty());
      QVERIFY(disconnected.tagPaths(QStringLiteral("Tag")).isEmpty());
    }
    QVERIFY(QDir().rmdir(root));
    QVERIFY(QDir().rename(offline, root));
    settings.reconcileAlbums(all);
    settings.reconcileTags(all);
    QCOMPARE(settings.albumPaths(QStringLiteral("Album")), QStringList{path});
    QCOMPARE(settings.tagPaths(QStringLiteral("Tag")), QStringList{path});
  }

  void sameSizeAndTimeReplacementUpdatesModelIdentity() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       dir.filePath(QStringLiteral("profile")));
    const auto restoreProfile = qScopeGuard([this] {
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
    const QString path = dir.filePath(QStringLiteral("original.bmp"));
    const QString replacement = dir.filePath(QStringLiteral("replacement.tmp"));
    QImage image(16, 16, QImage::Format_RGB32);
    image.fill(Qt::red);
    QVERIFY(image.save(path, "BMP"));
    AppSettings settings;
    settings.setScanDownloads(false);
    QVERIFY(settings.addLibraryFolder(QUrl::fromLocalFile(dir.path())));
    CaptureModel model(&settings);
    QTRY_VERIFY_WITH_TIMEOUT(!model.scanning(), 5000);
    QVERIFY(model.rowOf(path) >= 0);
    const CaptureRecord original = model.recordAt(model.rowOf(path));
    const QImage oldTile = ThumbnailCache::thumbnail(path, QSize(8, 8), 1.0);
    QVERIFY(oldTile.pixelColor(4, 4).red() > 200);
    image.fill(Qt::blue);
    QVERIFY(image.save(replacement, "BMP"));
    QFile file(replacement);
    QVERIFY(file.open(QIODevice::ReadWrite));
    QVERIFY(file.setFileTime(QFileInfo(path).lastModified(), QFileDevice::FileModificationTime));
    file.close();
    QCOMPARE(QFileInfo(replacement).size(), original.bytes);
    QVERIFY(::rename(QFile::encodeName(replacement).constData(), QFile::encodeName(path).constData()) == 0);
    model.refresh();
    QTRY_VERIFY_WITH_TIMEOUT(!model.scanning(), 5000);
    const CaptureRecord fresh = model.recordAt(model.rowOf(path));
    QCOMPARE(fresh.bytes, original.bytes);
    QCOMPARE(fresh.modified, original.modified);
    QVERIFY(fresh.inode != original.inode);
    QVERIFY(fresh.thumbnailVersion != original.thumbnailVersion);
    const QImage newTile = ThumbnailCache::thumbnail(path, QSize(8, 8), 1.0);
    QVERIFY(newTile.pixelColor(4, 4).blue() > 200);
    struct stat status {};
    QVERIFY(::stat(QFile::encodeName(path).constData(), &status) == 0);
    QCOMPARE(fresh.inode, quint64(status.st_ino));
    QCOMPARE(fresh.device, quint64(status.st_dev));
  }

  void legacyVideoResumePositionsMigrateOnce() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       dir.filePath(QStringLiteral("profile")));
    const QByteArray oldData = qgetenv("XDG_DATA_HOME");
    qputenv("XDG_DATA_HOME", dir.filePath(QStringLiteral("data")).toUtf8());
    const auto restoreProfile = qScopeGuard([this, oldData] {
      qputenv("XDG_DATA_HOME", oldData);
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
    const QString first = dir.filePath(QStringLiteral("a.mp4"));
    const QString second = dir.filePath(QStringLiteral("b.mp4"));
    for (const QString& path : {first, second}) {
      QFile file(path);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write("video");
    }
    QSettings stored(QSettings::IniFormat, QSettings::UserScope,
                     QStringLiteral("omaroll"), QStringLiteral("omaroll"));
    stored.setValue(QStringLiteral("playback/positions"), QVariantMap{
        {first, 12000}, {second, 34000}, {dir.filePath(QStringLiteral("gone.mp4")), 56000}});
    stored.sync();
    {
      AppSettings settings;
      QCOMPARE(settings.videoPosition(first), 12000);
      QCOMPARE(settings.videoPosition(second), 34000);
      settings.setVideoPosition(second, 45000);
      // The migration drops entries for missing files, so the settings file
      // it read was copied first, legacy map included.
      const QDir backups(settings.backupDirectory());
      const QStringList copies = backups.entryList(
          {QStringLiteral("settings-before-resume-migration-*.ini")}, QDir::Files);
      QCOMPARE(copies.size(), 1);
      QSettings copy(backups.filePath(copies.first()), QSettings::IniFormat);
      QCOMPARE(copy.value(QStringLiteral("playback/positions")).toMap().size(), 3);
    }
    stored.sync();
    QVERIFY(!stored.contains(QStringLiteral("playback/positions")));
    const QVariantMap migrated = stored.value(QStringLiteral("playback/positionsV2")).toMap();
    QCOMPARE(migrated.size(), 2);
    QCOMPARE(stored.value(QStringLiteral("playback/positionRecencyV2")).toStringList(),
             QStringList({FileVersion::key(second), FileVersion::key(first)}));
    QCOMPARE(migrated.value(FileVersion::key(first)).toLongLong(), 12000);
    QCOMPARE(migrated.value(FileVersion::key(second)).toLongLong(), 45000);
    AppSettings reloaded;
    QCOMPARE(reloaded.videoPosition(first), 12000);
    QCOMPARE(reloaded.videoPosition(second), 45000);
    // Existing V2 positions take precedence over stale path-keyed positions.
    stored.setValue(QStringLiteral("playback/positions"), QVariantMap{{first, 99999}});
    stored.sync();
    AppSettings current;
    QCOMPARE(current.videoPosition(first), 12000);
    stored.sync();
    QVERIFY(!stored.contains(QStringLiteral("playback/positions")));
  }

  void organizationBackupRoundTripsAndRejectsBadFiles() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString suffix = QString::number(QRandomGenerator::global()->generate());
    const QString album = QStringLiteral("Backup album ") + suffix;
    const QString tag = QStringLiteral("Backup tag ") + suffix;
    const QString child = tag + QStringLiteral("/Japan");
    const QString collection = QStringLiteral("Backup view ") + suffix;
    const QString file = dir.filePath(QStringLiteral("a.png"));
    QImage(10, 10, QImage::Format_RGB32).save(file);

    AppSettings settings;
    settings.deleteAlbum(album);
    settings.deleteTag(tag);
    settings.deleteSmartCollection(collection);
    QVERIFY(settings.createAlbum(album));
    QVERIFY(settings.addToAlbum(album, {file}));
    QVERIFY(settings.createTag(child));
    QVERIFY(settings.addTag(tag, {file}));
    settings.setFavorite({file}, true);
    settings.setRating({file}, 4);
    settings.setCaption(file, QStringLiteral("A caption"));
    QVariantMap view;
    view.insert(QStringLiteral("favorites"), true);
    view.insert(QStringLiteral("tag"), tag);
    QVERIFY(settings.saveSmartCollection(collection, view));

    const QString backup = dir.filePath(QStringLiteral("backup.json"));
    const QVariantMap exported = settings.exportOrganization(backup);
    QVERIFY2(exported.value(QStringLiteral("ok")).toBool(),
             qPrintable(exported.value(QStringLiteral("message")).toString()));
    QVERIFY(QFileInfo::exists(backup));

    // A profile with none of it gets it all back from the file.
    AppSettings restored;
    restored.deleteAlbum(album);
    restored.deleteTag(tag);
    restored.deleteSmartCollection(collection);
    restored.setFavorite({file}, false);
    restored.setRating({file}, 0);
    restored.setCaption(file, QString());
    QVERIFY(!restored.albumNames().contains(album));
    QVERIFY(!restored.tagNames().contains(child));

    const QVariantMap imported = restored.importOrganization(backup);
    QVERIFY2(imported.value(QStringLiteral("ok")).toBool(),
             qPrintable(imported.value(QStringLiteral("message")).toString()));
    QCOMPARE(restored.albumPaths(album), QStringList {file});
    QCOMPARE(restored.tagPaths(tag), QStringList {file});
    QVERIFY(restored.isFavorite(file));
    QCOMPARE(restored.rating(file), 4);
    QCOMPARE(restored.caption(file), QStringLiteral("A caption"));
    QCOMPARE(restored.smartCollection(collection), view);

    // A malformed file is refused and changes nothing.
    const QString broken = dir.filePath(QStringLiteral("broken.json"));
    {
      QFile handle(broken);
      QVERIFY(handle.open(QIODevice::WriteOnly));
      handle.write("{not json");
    }
    QVERIFY(!restored.importOrganization(broken).value(QStringLiteral("ok")).toBool());
    QCOMPARE(restored.albumPaths(album), QStringList {file});
    QVERIFY(restored.isFavorite(file));

    // Valid JSON that is not one of ours is refused as well.
    const QString foreign = dir.filePath(QStringLiteral("foreign.json"));
    {
      QFile handle(foreign);
      QVERIFY(handle.open(QIODevice::WriteOnly));
      handle.write("{\"version\":1}");
    }
    QVERIFY(!restored.importOrganization(foreign).value(QStringLiteral("ok")).toBool());
    QCOMPARE(restored.albumPaths(album), QStringList {file});

    // One of ours but missing sections: refused rather than read as empty
    // collections, which would wipe the profile and still call it success.
    const QString incomplete = dir.filePath(QStringLiteral("incomplete.json"));
    {
      QFile handle(incomplete);
      QVERIFY(handle.open(QIODevice::WriteOnly));
      handle.write("{\"format\":\"omaroll.organization\",\"version\":1,\"albums\":{}}");
    }
    QVERIFY(!restored.importOrganization(incomplete).value(QStringLiteral("ok")).toBool());
    QCOMPARE(restored.albumPaths(album), QStringList {file});
    QVERIFY(restored.isFavorite(file));

    restored.deleteAlbum(album);
    restored.deleteTag(tag);
    restored.deleteSmartCollection(collection);
    restored.setFavorite({file}, false);
    restored.setRating({file}, 0);
    restored.setCaption(file, QString());
  }

  void importedOrganizationNormalizesNamesAndFillsAncestors() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString file = dir.filePath(QStringLiteral("member.png"));
    QImage(10, 10, QImage::Format_RGB32).save(file);
    const QString backup = dir.filePath(QStringLiteral("odd.json"));
    {
      QFile handle(backup);
      QVERIFY(handle.open(QIODevice::WriteOnly));
      const QByteArray payload =
          QByteArrayLiteral("{\"format\":\"omaroll.organization\",\"version\":1,")
          + QByteArrayLiteral("\"albums\":{\"Bad/Name\":[]},\"tags\":{\"Travel//Japan\":[{\"path\":\"")
          + file.toUtf8()
          + QByteArrayLiteral("\",\"bytes\":0,\"modified\":0,\"fingerprint\":\"\",\"device\":\"0\",\"inode\":\"0\"}]},\"favorites\":[],\"hidden\":[],\"ratings\":{},")
          + QByteArrayLiteral("\"captions\":{},\"smartCollections\":{}}");
      handle.write(payload);
    }

    AppSettings settings;
    settings.deleteTag(QStringLiteral("Travel"));
    const QVariantMap result = settings.importOrganization(backup);
    QVERIFY2(result.value(QStringLiteral("ok")).toBool(),
             qPrintable(result.value(QStringLiteral("message")).toString()));
    // A slash cannot appear in an album name anywhere else, so it is dropped.
    QVERIFY(!settings.albumNames().contains(QStringLiteral("Bad/Name")));
    // The doubled slash collapses and the required parent tag is created.
    QVERIFY(settings.tagNames().contains(QStringLiteral("Travel")));
    QVERIFY(settings.tagNames().contains(QStringLiteral("Travel/Japan")));
    QCOMPARE(settings.tagPaths(QStringLiteral("Travel/Japan")), QStringList {file});
    settings.deleteTag(QStringLiteral("Travel"));
  }

  void organizationBackupRecoversMarksAfterAMove_data() {
    QTest::addColumn<bool>("copyMove");
    QTest::newRow("inode") << false;
    QTest::newRow("fingerprint") << true;
  }

  void organizationBackupRecoversMarksAfterAMove() {
    QFETCH(bool, copyMove);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto restoreProfile = qScopeGuard([this] {
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
    const QString original = dir.filePath(QStringLiteral("before.png"));
    const QString moved = dir.filePath(QStringLiteral("after.png"));
    const QString backup = dir.filePath(QStringLiteral("backup.json"));
    QImage image(10, 10, QImage::Format_RGB32);
    image.fill(Qt::green);
    QVERIFY(image.save(original, "PNG"));
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       dir.filePath(QStringLiteral("source-profile")));
    {
      AppSettings source;
      source.setFavorite({original}, true);
      source.setHidden({original}, true);
      source.setRating({original}, 5);
      source.setCaption(original, QStringLiteral("Moved before restore"));
      QVERIFY(source.exportOrganization(backup).value(QStringLiteral("ok")).toBool());
    }
    if (copyMove) {
      QVERIFY(QFile::copy(original, moved));
      QVERIFY(QFile::remove(original));
    } else {
      QVERIFY(QFile::rename(original, moved));
    }
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       dir.filePath(QStringLiteral("fresh-profile")));
    {
      AppSettings restored;
      QVERIFY(restored.markedPaths().isEmpty());
      QVERIFY(restored.importOrganization(backup).value(QStringLiteral("ok")).toBool());
    }
    {
      // Recovery after restarting must use identities persisted by import,
      // without ever seeing the file at its original path in this profile.
      AppSettings reloaded;
      const auto records = CaptureScanner::scan(
          {{dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video}});
      QCOMPARE(records.size(), 1);
      reloaded.reconcileMarks(records);
      QVERIFY(!reloaded.markedPaths().contains(original));
      QCOMPARE(reloaded.markedPaths(), QStringList {moved});
      QVERIFY(reloaded.isFavorite(moved));
      QVERIFY(reloaded.isHidden(moved));
      QCOMPARE(reloaded.rating(moved), 5);
      QCOMPARE(reloaded.caption(moved), QStringLiteral("Moved before restore"));
    }
  }

  void legacyOrganizationBackupDoesNotReuseOldMarkIdentities() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       dir.filePath(QStringLiteral("profile")));
    const auto restoreProfile = qScopeGuard([this] {
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
    const QString original = dir.filePath(QStringLiteral("before.png"));
    const QString moved = dir.filePath(QStringLiteral("after.png"));
    const QString backup = dir.filePath(QStringLiteral("legacy.json"));
    QImage image(10, 10, QImage::Format_RGB32);
    image.fill(Qt::blue);
    QVERIFY(image.save(original, "PNG"));
    AppSettings settings;
    settings.setFavorite({original}, true);
    QVERIFY(settings.exportOrganization(backup).value(QStringLiteral("ok")).toBool());
    QFile file(backup);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QJsonObject legacy = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    legacy.remove(QStringLiteral("markIdentities"));
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    const QByteArray payload = QJsonDocument(legacy).toJson();
    QCOMPARE(file.write(payload), qint64(payload.size()));
    file.close();
    QVERIFY(QFile::rename(original, moved));
    QVERIFY(settings.importOrganization(backup).value(QStringLiteral("ok")).toBool());
    auto records = CaptureScanner::scan(
        {{dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video}});
    settings.reconcileMarks(records);
    QVERIFY(settings.isFavorite(original));
    QVERIFY(!settings.isFavorite(moved));

    // Legacy marks can still acquire an identity when their file is present,
    // then follow subsequent external renames as before.
    QVERIFY(QFile::rename(moved, original));
    records = CaptureScanner::scan(
        {{dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video}});
    settings.reconcileMarks(records);
    QVERIFY(QFile::rename(original, moved));
    records = CaptureScanner::scan(
        {{dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video}});
    settings.reconcileMarks(records);
    QVERIFY(!settings.isFavorite(original));
    QVERIFY(settings.isFavorite(moved));
  }

  void organizationBackupAcceptsLegacyMarkIdentities_data() {
    QTest::addColumn<bool>("knownBytes");
    QTest::newRow("empty-fingerprint") << true;
    QTest::newRow("unknown-size") << false;
  }

  void organizationBackupAcceptsLegacyMarkIdentities() {
    QFETCH(bool, knownBytes);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       dir.filePath(QStringLiteral("profile")));
    const auto restoreProfile = qScopeGuard([this] {
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
    const QString path = dir.filePath(QStringLiteral("unavailable.png"));
    const QString backup = dir.filePath(QStringLiteral("backup.json"));
    {
      QSettings stored(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("omaroll"), QStringLiteral("omaroll"));
      stored.setValue(QStringLiteral("library/favorites"), QStringList{path});
      stored.setValue(QStringLiteral("library/markIdentities"), QVariantMap{
          {path, QVariantMap{{QStringLiteral("bytes"), knownBytes ? 10 : -1},
                            {QStringLiteral("modified"), 1000},
                            {QStringLiteral("fingerprint"), QByteArray()},
                            {QStringLiteral("device"), QStringLiteral("1")},
                            {QStringLiteral("inode"), QStringLiteral("2")}}}});
      stored.sync();
    }
    AppSettings settings;
    QVERIFY(settings.isFavorite(path));
    QVERIFY(settings.exportOrganization(backup).value(QStringLiteral("ok")).toBool());
    QFile file(backup);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const auto identities = QJsonDocument::fromJson(file.readAll()).object()
                                .value(QStringLiteral("markIdentities")).toObject();
    QCOMPARE(identities.contains(path), knownBytes);
    if (knownBytes) {
      QCOMPARE(identities.value(path).toObject().value(QStringLiteral("fingerprint")).toString(),
               QString());
    }
    settings.setFavorite({path}, false);
    QVERIFY(settings.importOrganization(backup).value(QStringLiteral("ok")).toBool());
    QVERIFY(settings.isFavorite(path));
    AppSettings restored;
    QVERIFY(restored.isFavorite(path));
  }

  void invalidBackupMarkIdentitiesLeaveOrganizationUntouched() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       dir.filePath(QStringLiteral("profile")));
    const auto restoreProfile = qScopeGuard([this] {
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
    const QString path = dir.filePath(QStringLiteral("marked.png"));
    const QString backup = dir.filePath(QStringLiteral("backup.json"));
    const QString broken = dir.filePath(QStringLiteral("broken.json"));
    QImage image(10, 10, QImage::Format_RGB32);
    image.fill(Qt::red);
    QVERIFY(image.save(path, "PNG"));
    AppSettings settings;
    settings.setFavorite({path}, true);
    settings.setHidden({path}, true);
    settings.setRating({path}, 4);
    settings.setCaption(path, QStringLiteral("Unchanged"));
    QVERIFY(settings.createAlbum(QStringLiteral("Keep album")));
    QVERIFY(settings.addToAlbum(QStringLiteral("Keep album"), {path}));
    QVERIFY(settings.createTag(QStringLiteral("Keep tag")));
    QVERIFY(settings.addTag(QStringLiteral("Keep tag"), {path}));
    QVERIFY(settings.saveSmartCollection(QStringLiteral("Keep view"),
                                         {{QStringLiteral("favorites"), true}}));
    QVERIFY(settings.exportOrganization(backup).value(QStringLiteral("ok")).toBool());
    QFile file(backup);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QJsonObject expected = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    const QJsonObject identity =
        expected.value(QStringLiteral("markIdentities")).toObject().value(path).toObject();
    QVERIFY(!identity.isEmpty());

    // Use otherwise valid replacement organization, so accepting any damaged
    // identity would visibly wipe the current profile.
    QJsonObject replacement = expected;
    replacement.insert(QStringLiteral("albums"), QJsonObject());
    replacement.insert(QStringLiteral("tags"), QJsonObject());
    replacement.insert(QStringLiteral("hidden"), QJsonArray());
    replacement.insert(QStringLiteral("ratings"), QJsonObject());
    replacement.insert(QStringLiteral("captions"), QJsonObject());
    replacement.insert(QStringLiteral("smartCollections"), QJsonObject());
    QList<QJsonValue> malformed {QJsonValue(QJsonValue::Null), QJsonArray(),
                                QJsonObject {{path, false}},
                                QJsonObject {{QStringLiteral(""), identity}},
                                QJsonObject {{dir.filePath(QStringLiteral("unmarked.png")), identity}}};
    const QList<QPair<QString, QJsonValue>> invalidFields {
        {QStringLiteral("bytes"), QJsonValue(QJsonValue::Undefined)},
        {QStringLiteral("bytes"), -1},
        {QStringLiteral("bytes"), 1.5},
        {QStringLiteral("bytes"), 1e30},
        {QStringLiteral("bytes"), QStringLiteral("10")},
        {QStringLiteral("modified"), QJsonValue(QJsonValue::Undefined)},
        {QStringLiteral("modified"), 0.5},
        {QStringLiteral("modified"), -1e30},
        {QStringLiteral("fingerprint"), QStringLiteral("not base64!")},
        {QStringLiteral("fingerprint"), QString::fromLatin1(QByteArray(31, 'x').toBase64())},
        {QStringLiteral("fingerprint"), 123},
        {QStringLiteral("device"), 1},
        {QStringLiteral("device"), QStringLiteral("-1")},
        {QStringLiteral("device"), QStringLiteral("18446744073709551616")},
        {QStringLiteral("inode"), QJsonValue(QJsonValue::Undefined)},
        {QStringLiteral("inode"), QStringLiteral("invalid")}};
    for (const auto& field : invalidFields) {
      QJsonObject row = identity;
      row.insert(field.first, field.second);
      malformed.append(QJsonObject {{path, row}});
    }

    QSignalSpy marksChanged(&settings, &AppSettings::marksChanged);
    QSignalSpy albumsChanged(&settings, &AppSettings::albumsChanged);
    QSignalSpy tagsChanged(&settings, &AppSettings::tagsChanged);
    QSignalSpy viewsChanged(&settings, &AppSettings::smartCollectionsChanged);
    QSettings stored(QSettings::IniFormat, QSettings::UserScope,
                     QStringLiteral("omaroll"), QStringLiteral("omaroll"));
    stored.sync();
    QVariantMap before;
    for (const QString& key : stored.allKeys()) {
      before.insert(key, stored.value(key));
    }
    expected.remove(QStringLiteral("exportedAt"));
    for (const QJsonValue& value : malformed) {
      replacement.insert(QStringLiteral("markIdentities"), value);
      QFile damaged(broken);
      QVERIFY(damaged.open(QIODevice::WriteOnly | QIODevice::Truncate));
      const QByteArray payload = QJsonDocument(replacement).toJson();
      QCOMPARE(damaged.write(payload), qint64(payload.size()));
      damaged.close();
      QVERIFY(!settings.importOrganization(broken).value(QStringLiteral("ok")).toBool());
      QVERIFY(settings.exportOrganization(backup).value(QStringLiteral("ok")).toBool());
      QVERIFY(file.open(QIODevice::ReadOnly));
      QJsonObject after = QJsonDocument::fromJson(file.readAll()).object();
      file.close();
      after.remove(QStringLiteral("exportedAt"));
      QCOMPARE(after, expected);
      stored.sync();
      QVariantMap persisted;
      for (const QString& key : stored.allKeys()) {
        persisted.insert(key, stored.value(key));
      }
      QCOMPARE(persisted, before);
    }
    QCOMPARE(marksChanged.size(), 0);
    QCOMPARE(albumsChanged.size(), 0);
    QCOMPARE(tagsChanged.size(), 0);
    QCOMPARE(viewsChanged.size(), 0);
  }

  void externalRenameAtHashGrowthBoundaryKeepsUnrelatedMarks_data() {
    QTest::addColumn<int>("markCount");
    QTest::addColumn<bool>("markedDestination");
    QHash<QString, int> probe;
    probe.insert(QStringLiteral("first"), 1);
    const int capacity = static_cast<int>(probe.capacity());
    QTest::newRow("first-growth") << capacity << false;
    QTest::newRow("second-growth") << capacity * 2 << false;
    QTest::newRow("third-growth") << capacity * 4 << false;
    QTest::newRow("destination-collision") << capacity << true;
  }

  void externalRenameAtHashGrowthBoundaryKeepsUnrelatedMarks() {
    QFETCH(int, markCount);
    QFETCH(bool, markedDestination);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       dir.filePath(QStringLiteral("profile")));
    const auto restoreProfile = qScopeGuard([this] {
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
    const QString original = dir.filePath(QStringLiteral("before.png"));
    const QString moved = dir.filePath(QStringLiteral("after.png"));
    QImage image(10, 10, QImage::Format_RGB32);
    image.fill(Qt::yellow);
    QVERIFY(image.save(original, "PNG"));
    {
      AppSettings source;
      source.setRating({original}, 3);
      source.setCaption(original, QStringLiteral("Source caption"));
    }
    QStringList ratings {QStringLiteral("3:") + original};
    QVariantMap captions {{original, QStringLiteral("Source caption")}};
    if (markedDestination) {
      ratings.append(QStringLiteral("5:") + moved);
      captions.insert(moved, QStringLiteral("Destination caption"));
    }
    QStringList unrelated;
    while (ratings.size() < markCount) {
      const QString path = dir.filePath(QStringLiteral("unrelated-%1.png").arg(ratings.size()));
      ratings.append(QStringLiteral("2:") + path);
      captions.insert(path, QStringLiteral("Caption for ") + path);
      unrelated.append(path);
    }
    {
      // Fill both hashes exactly to Qt's growth boundary without undo snapshots
      // or pre-reservation masking insertion's iterator invalidation.
      QSettings stored(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("omaroll"), QStringLiteral("omaroll"));
      stored.setValue(QStringLiteral("library/ratings"), ratings);
      stored.setValue(QStringLiteral("library/captions"), captions);
      stored.sync();
    }
    {
      AppSettings settings;
      QCOMPARE(settings.ratedCount(), markCount);
      QVERIFY(QFile::rename(original, moved));
      const auto records = CaptureScanner::scan(
          {{dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video}});
      QCOMPARE(records.size(), 1);
      settings.reconcileMarks(records);
      QCOMPARE(settings.rating(original), 0);
      QVERIFY(settings.caption(original).isEmpty());
      QCOMPARE(settings.rating(moved), markedDestination ? 5 : 3);
      QCOMPARE(settings.caption(moved), markedDestination ? QStringLiteral("Destination caption")
                                                          : QStringLiteral("Source caption"));
      QCOMPARE(settings.ratedCount(), markedDestination ? markCount - 1 : markCount);
      for (const QString& path : unrelated) {
        QCOMPARE(settings.rating(path), 2);
        QCOMPARE(settings.caption(path), QStringLiteral("Caption for ") + path);
      }
    }
    AppSettings reloaded;
    QCOMPARE(reloaded.rating(original), 0);
    QVERIFY(reloaded.caption(original).isEmpty());
    QCOMPARE(reloaded.rating(moved), markedDestination ? 5 : 3);
    QCOMPARE(reloaded.caption(moved), markedDestination ? QStringLiteral("Destination caption")
                                                      : QStringLiteral("Source caption"));
    QCOMPARE(reloaded.ratedCount(), markedDestination ? markCount - 1 : markCount);
    for (const QString& path : unrelated) {
      QCOMPARE(reloaded.rating(path), 2);
      QCOMPARE(reloaded.caption(path), QStringLiteral("Caption for ") + path);
    }
  }

  void marksFollowAFileMovedOutsideOmaroll() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString original = dir.filePath(QStringLiteral("moved.png"));
    QImage image(40, 30, QImage::Format_RGB32);
    image.fill(Qt::cyan);
    QVERIFY(image.save(original, "PNG"));

    AppSettings settings;
    settings.setFavorite({original}, true);
    settings.setRating({original}, 5);
    settings.setCaption(original, QStringLiteral("Keep me"));
    settings.setHidden({original}, true);
    QVERIFY(settings.isFavorite(original));

    // Renamed outside the app. The inode is unchanged, so the identity match
    // finds it and every mark follows.
    const QString renamed = dir.filePath(QStringLiteral("moved-renamed.png"));
    QVERIFY(QFile::rename(original, renamed));
    CaptureRecord renamedRecord;
    renamedRecord.path = renamed;
    renamedRecord.bytes = QFileInfo(renamed).size();
    renamedRecord.modified = QFileInfo(renamed).lastModified().toMSecsSinceEpoch();
    settings.reconcileMarks({renamedRecord});

    QVERIFY(!settings.isFavorite(original));
    QVERIFY(settings.isFavorite(renamed));
    QVERIFY(settings.isHidden(renamed));
    QCOMPARE(settings.rating(renamed), 5);
    QCOMPARE(settings.caption(renamed), QStringLiteral("Keep me"));

    // A copy to a new inode with the original removed is the cross-filesystem
    // move: same size, new inode, so the content fingerprint has to match.
    const QString copied = dir.filePath(QStringLiteral("moved-copied.png"));
    QVERIFY(QFile::copy(renamed, copied));
    QVERIFY(QFile::remove(renamed));
    CaptureRecord copiedRecord;
    copiedRecord.path = copied;
    copiedRecord.bytes = QFileInfo(copied).size();
    copiedRecord.modified = QFileInfo(copied).lastModified().toMSecsSinceEpoch();
    settings.reconcileMarks({copiedRecord});

    QVERIFY(settings.isFavorite(copied));
    QCOMPARE(settings.rating(copied), 5);
    QCOMPARE(settings.caption(copied), QStringLiteral("Keep me"));

    // The recovery survives a reload.
    AppSettings reloaded;
    QVERIFY(reloaded.isFavorite(copied));
    QVERIFY(reloaded.isHidden(copied));
    QCOMPARE(reloaded.rating(copied), 5);

    // An equal-sized but different file must not steal the mark. Two
    // uncompressed BMPs of the same dimensions are byte-for-byte the same
    // length, so only the content fingerprint can tell them apart.
    QImage other(40, 30, QImage::Format_RGB32);
    other.fill(Qt::magenta);
    const QString bmpA = dir.filePath(QStringLiteral("same-size-a.bmp"));
    const QString bmpB = dir.filePath(QStringLiteral("same-size-b.bmp"));
    QVERIFY(QImage(40, 30, QImage::Format_RGB32).save(bmpA, "BMP"));
    QVERIFY(other.save(bmpB, "BMP"));
    QCOMPARE(QFileInfo(bmpA).size(), QFileInfo(bmpB).size());
    settings.setFavorite({bmpA}, true);
    QVERIFY(QFile::remove(bmpA));
    CaptureRecord decoyRecord;
    decoyRecord.path = bmpB;
    decoyRecord.bytes = QFileInfo(bmpB).size();
    decoyRecord.modified = QFileInfo(bmpB).lastModified().toMSecsSinceEpoch();
    settings.reconcileMarks({decoyRecord});
    QVERIFY(!settings.isFavorite(bmpB));
    QVERIFY(settings.isFavorite(copied));

    settings.setFavorite({copied}, false);
    settings.setRating({copied}, 0);
    settings.setCaption(copied, QString());
    settings.setHidden({copied}, false);
    settings.setFavorite({bmpA, bmpB}, false);
  }

  void reusedInodeDoesNotStealMarks_data() {
    QTest::addColumn<bool>("knownFingerprint");
    QTest::newRow("known-content") << true;
    QTest::newRow("legacy-identity") << false;
  }

  void reusedInodeDoesNotStealMarks() {
    QFETCH(bool, knownFingerprint);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       dir.filePath(QStringLiteral("profile")));
    const auto restoreProfile = qScopeGuard([this] {
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
    const QString original = dir.filePath(QStringLiteral("original.bmp"));
    const QString unrelated = dir.filePath(QStringLiteral("unrelated.bmp"));
    for (const QString& path : {original, unrelated}) {
      QFile file(path);
      QVERIFY(file.open(QIODevice::WriteOnly));
      QCOMPARE(file.write(QByteArray(4096, path == original ? 'a' : 'b')), qint64(4096));
    }
    const auto records = CaptureScanner::scan(
        {{dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video}});
    QCOMPARE(records.size(), 2);
    CaptureRecord reused;
    for (const auto& record : records) {
      if (record.path == original) reused = record;
    }
    QVERIFY(reused.inode != 0);
    reused.path = unrelated; // Model an equal-sized file reusing the remembered inode.
    {
      AppSettings settings;
      settings.setFavorite({original}, true);
      settings.setHidden({original}, true);
      settings.setRating({original}, 4);
      settings.setCaption(original, QStringLiteral("Original caption"));
    }
    if (!knownFingerprint) {
      QSettings stored(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("omaroll"), QStringLiteral("omaroll"));
      QVariantMap identities = stored.value(QStringLiteral("library/markIdentities")).toMap();
      QVariantMap identity = identities.value(original).toMap();
      identity.remove(QStringLiteral("fingerprint"));
      identities.insert(original, identity);
      stored.setValue(QStringLiteral("library/markIdentities"), identities);
      stored.sync();
    }
    QVERIFY(QFile::remove(original));
    {
      AppSettings settings;
      // Retain the unavailable mark through a scan before the inode reappears.
      settings.reconcileMarks({});
      settings.reconcileMarks({reused});
      settings.reconcileMarks({reused});
    }
    AppSettings reloaded;
    const QString marked = knownFingerprint ? original : unrelated;
    const QString unmarked = knownFingerprint ? unrelated : original;
    QVERIFY(reloaded.isFavorite(marked));
    QVERIFY(reloaded.isHidden(marked));
    QCOMPARE(reloaded.rating(marked), 4);
    QCOMPARE(reloaded.caption(marked), QStringLiteral("Original caption"));
    QVERIFY(!reloaded.isFavorite(unmarked));
    QVERIFY(!reloaded.isHidden(unmarked));
    QCOMPARE(reloaded.rating(unmarked), 0);
    QVERIFY(reloaded.caption(unmarked).isEmpty());
  }

  void retainedMarkFingerprintCacheTracksContentAndMarkIdentity() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       dir.filePath(QStringLiteral("profile")));
    const auto restoreProfile = qScopeGuard([this] {
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
    const QString first = dir.filePath(QStringLiteral("first.bmp"));
    const QString second = dir.filePath(QStringLiteral("second.bmp"));
    const QString candidate = dir.filePath(QStringLiteral("candidate.bmp"));
    for (const QString& path : {first, second}) {
      QFile file(path);
      QVERIFY(file.open(QIODevice::WriteOnly));
      QCOMPARE(file.write(QByteArray(4096, path == first ? 'a' : 'b')), qint64(4096));
    }
    AppSettings settings;
    settings.setFavorite({first}, true);
    settings.setHidden({second}, true);
    QVERIFY(QFile::copy(second, candidate));
    QVERIFY(QFile::remove(first));
    QVERIFY(QFile::remove(second));
    auto records = CaptureScanner::scan(
        {{dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video}});
    QCOMPARE(records.size(), 1);
    settings.reconcileMarks(records);
    // A mismatch against one mark must not suppress a match against another.
    QVERIFY(settings.isFavorite(first));
    QVERIFY(!settings.isFavorite(candidate));
    QVERIFY(settings.isHidden(candidate));
    settings.reconcileMarks(records);
    QVERIFY(settings.isFavorite(first));

    struct stat before {};
    QVERIFY(::stat(QFile::encodeName(candidate).constData(), &before) == 0);
    QTest::qWait(50);
    QFile changed(candidate);
    QVERIFY(changed.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(changed.write(QByteArray(4096, 'a')), qint64(4096));
    changed.close();
    const timespec times[] = {before.st_atim, before.st_mtim};
    QVERIFY(::utimensat(AT_FDCWD, QFile::encodeName(candidate).constData(), times, 0) == 0);
    // Same path, size, inode and exact mtime: ctime must invalidate the hash.
    records = CaptureScanner::scan(
        {{dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video}});
    settings.reconcileMarks(records);
    QVERIFY(!settings.isFavorite(first));
    QVERIFY(settings.isFavorite(candidate));
    QVERIFY(settings.isHidden(candidate));
  }

  void retainedMarksLeaveAmbiguousOrExcessiveFingerprintCandidatesUnresolved_data() {
    QTest::addColumn<int>("candidateCount");
    QTest::newRow("ambiguous") << 2;
    QTest::newRow("bounded-fingerprinting") << 129;
  }

  void retainedMarksLeaveAmbiguousOrExcessiveFingerprintCandidatesUnresolved() {
    QFETCH(int, candidateCount);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       dir.filePath(QStringLiteral("profile")));
    const auto restoreProfile = qScopeGuard([this] {
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
    const QString original = dir.filePath(QStringLiteral("original.bmp"));
    QFile file(original);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(QByteArray(4096, 'a')), qint64(4096));
    file.close();
    AppSettings settings;
    settings.setFavorite({original}, true);
    for (int index = 0; index < candidateCount; ++index) {
      const QString path = dir.filePath(QStringLiteral("candidate-%1.bmp").arg(index));
      QVERIFY(QFile::copy(original, path));
      QFile copy(path);
      QVERIFY(copy.open(QIODevice::ReadWrite));
      QVERIFY(copy.setFileTime(QDateTime::fromMSecsSinceEpoch(1000), QFileDevice::FileModificationTime));
    }
    QVERIFY(QFile::remove(original));
    const auto records = CaptureScanner::scan(
        {{dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video}});
    QCOMPARE(records.size(), candidateCount);
    settings.reconcileMarks(records);
    settings.reconcileMarks(records);
    QCOMPARE(settings.markedPaths(), QStringList{original});
  }

  // A file written for a Trash undo test, with |bytes| as its content.
  static bool writeFile(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
  }

  static QByteArray readFile(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
  }

  static QString trashInfoFor(const QString& trashPath) {
    const QFileInfo trashed(trashPath);
    return QFileInfo(trashed.absolutePath()).absolutePath() + QStringLiteral("/info/") +
           trashed.fileName() + QStringLiteral(".trashinfo");
  }

  void trashUndoRestoresTheSameFileAndRemovesItsTrashInfo() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("put back.png"));
    QVERIFY(writeFile(path, "original"));
    struct stat before {};
    QVERIFY(::lstat(QFile::encodeName(path).constData(), &before) == 0);
    ActionLauncher launcher;
    QVariantMap target = launcher.captureFileAction(path);
    target.insert(QStringLiteral("viewedPath"), path);
    const QVariantMap record = launcher.trashCaptured(target);
    QCOMPARE(record.value(QStringLiteral("path")).toString(), path);
    QCOMPARE(record.value(QStringLiteral("viewedPath")).toString(), path);
    const QString trashPath = record.value(QStringLiteral("trashPath")).toString();
    QVERIFY(QFileInfo::exists(trashPath));
    QVERIFY(QFileInfo::exists(trashInfoFor(trashPath)));
    QVERIFY(!QFileInfo::exists(path));

    AppSettings settings;
    QSignalSpy restored(&settings, &AppSettings::trashRestored);
    QObject origin;
    const int id = settings.pushTrashUndo({record}, &origin);
    QVERIFY(id > 0);
    QCOMPARE(settings.latestUndoId(), id);
    QCOMPARE(settings.undo(), QStringLiteral("Restored put back.png"));
    QCOMPARE(readFile(path), QByteArray("original"));
    struct stat after {};
    QVERIFY(::lstat(QFile::encodeName(path).constData(), &after) == 0);
    QCOMPARE(after.st_ino, before.st_ino);
    QVERIFY(!QFileInfo::exists(trashPath));
    QVERIFY(!QFileInfo::exists(trashInfoFor(trashPath)));
    QCOMPARE(restored.size(), 1);
    QCOMPARE(restored.first().at(1).value<QObject*>(), &origin);
    QCOMPARE(restored.first().at(0).toList().first().toMap().value(QStringLiteral("path")).toString(), path);
    QVERIFY(!settings.canUndo());
    QCOMPARE(settings.latestUndoId(), 0);
    // Nothing that cannot be restored joins the history.
    QCOMPARE(settings.pushTrashUndo({QVariantMap{{QStringLiteral("path"), path}}}), 0);
    QVERIFY(!settings.canUndo());
  }

  void trashUndoSharesOneOrderedHistoryWithMarks() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.filePath(QStringLiteral("profile")));
    const auto restoreProfile = qScopeGuard([this] {
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_scratch.filePath(QStringLiteral("config")));
    });
    const QString kept = dir.filePath(QStringLiteral("kept.png"));
    const QString trashed = dir.filePath(QStringLiteral("trashed.png"));
    QVERIFY(writeFile(kept, "kept"));
    QVERIFY(writeFile(trashed, "trashed"));
    AppSettings settings;
    ActionLauncher launcher;
    settings.setFavorite({kept}, true);
    QVERIFY(settings.pushTrashUndo({launcher.trashCaptured(launcher.captureFileAction(trashed))}) > 0);
    settings.setRating({kept}, 4);
    QVERIFY(!QFileInfo::exists(trashed));

    QCOMPARE(settings.undo(), QStringLiteral("Undone"));
    QCOMPARE(settings.rating(kept), 0);
    QVERIFY(!QFileInfo::exists(trashed));
    QCOMPARE(settings.undo(), QStringLiteral("Restored trashed.png"));
    QCOMPARE(readFile(trashed), QByteArray("trashed"));
    QVERIFY(settings.isFavorite(kept));
    QCOMPARE(settings.undo(), QStringLiteral("Undone"));
    QVERIFY(!settings.isFavorite(kept));
    QVERIFY(!settings.canUndo());

    // A restored backup or a relocation drops marks steps, not moves to Trash.
    QVERIFY(settings.pushTrashUndo({launcher.trashCaptured(launcher.captureFileAction(trashed))}) > 0);
    settings.setFavorite({kept}, true);
    const QString moved = dir.filePath(QStringLiteral("moved.png"));
    QVERIFY(QFile::rename(kept, moved));
    settings.relocatePath(kept, moved);
    QVERIFY(settings.canUndo());
    QCOMPARE(settings.undo(), QStringLiteral("Restored trashed.png"));
    QVERIFY(QFileInfo::exists(trashed));
    QVERIFY(settings.isFavorite(moved));
  }

  void trashUndoRefusesAnOccupiedPathAndAnEmptiedOrChangedTrash_data() {
    QTest::addColumn<QString>("change");
    QTest::newRow("occupied") << QStringLiteral("occupied");
    QTest::newRow("emptied") << QStringLiteral("emptied");
    QTest::newRow("replaced-in-trash") << QStringLiteral("replaced");
    QTest::newRow("folder-gone") << QStringLiteral("folder");
  }

  void trashUndoRefusesAnOccupiedPathAndAnEmptiedOrChangedTrash() {
    QFETCH(QString, change);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString folder = dir.filePath(QStringLiteral("folder"));
    QVERIFY(QDir().mkpath(folder));
    const QString path = folder + QStringLiteral("/photo.png");
    QVERIFY(writeFile(path, "original"));
    ActionLauncher launcher;
    const QVariantMap record = launcher.trashCaptured(launcher.captureFileAction(path));
    const QString trashPath = record.value(QStringLiteral("trashPath")).toString();
    QVERIFY(QFileInfo::exists(trashPath));
    QString expected;
    if (change == u"occupied") {
      QVERIFY(writeFile(path, "newcomer"));
      expected = QStringLiteral("Another file is already named photo.png. The trashed one is still in the Trash");
    } else if (change == u"emptied") {
      QVERIFY(QFile::remove(trashPath));
      QVERIFY(QFile::remove(trashInfoFor(trashPath)));
      expected = QStringLiteral("photo.png is no longer in the Trash");
    } else if (change == u"replaced") {
      QVERIFY(QFile::remove(trashPath));
      QVERIFY(writeFile(trashPath, "someone else"));
      expected = QStringLiteral("photo.png in the Trash is a different file now. Restore it from the file manager");
    } else {
      QVERIFY(QDir(folder).removeRecursively());
      expected = QStringLiteral("photo.png's folder is gone. It is still in the Trash");
    }
    AppSettings settings;
    QSignalSpy restored(&settings, &AppSettings::trashRestored);
    QVERIFY(settings.pushTrashUndo({record}) > 0);
    QCOMPARE(settings.undo(), expected);
    QCOMPARE(restored.size(), 0);
    // A refusal the user can fix stays undoable; one they can't is used up
    // rather than blocking older undo steps.
    const bool fixable = change == u"occupied" || change == u"folder";
    QCOMPARE(settings.canUndo(), fixable);
    if (change == u"occupied") {
      QCOMPARE(readFile(path), QByteArray("newcomer"));
      QCOMPARE(readFile(trashPath), QByteArray("original"));
      QVERIFY(QFileInfo::exists(trashInfoFor(trashPath)));
      QVERIFY(QFile::remove(path));
    } else if (change == u"folder") {
      QVERIFY(QDir().mkpath(folder));
    }
    if (fixable) {
      QCOMPARE(settings.undo(), QStringLiteral("Restored photo.png"));
      QCOMPARE(readFile(path), QByteArray("original"));
      QVERIFY(!QFileInfo::exists(trashPath));
      QVERIFY(!QFileInfo::exists(trashInfoFor(trashPath)));
      QVERIFY(!settings.canUndo());
    } else if (change == u"replaced") {
      QCOMPARE(readFile(trashPath), QByteArray("someone else"));
      QVERIFY(!QFileInfo::exists(path));
    } else {
      QVERIFY(!QFileInfo::exists(path));
    }
    if (QFileInfo::exists(trashPath)) QFile::remove(trashPath);
    QFile::remove(trashInfoFor(trashPath));
  }

  void trashUndoRestoresFromAVolumeTrashAndKeepsSymlinks() {
    // A file on another volume goes to that volume's .Trash-<uid>, which has
    // the same files/ and info/ layout as the home Trash.
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString volumeTrash = dir.filePath(QStringLiteral(".Trash-%1").arg(::getuid()));
    QVERIFY(QDir().mkpath(volumeTrash + QStringLiteral("/files")));
    QVERIFY(QDir().mkpath(volumeTrash + QStringLiteral("/info")));
    const QString path = dir.filePath(QStringLiteral("on volume.jpg"));
    QVERIFY(writeFile(path, "volume"));
    const QString trashPath = volumeTrash + QStringLiteral("/files/on volume.jpg");
    QVERIFY(writeFile(trashInfoFor(trashPath), "[Trash Info]\nPath=on%20volume.jpg\n"));
    QVERIFY(QFile::rename(path, trashPath));
    struct stat entry {};
    QVERIFY(::lstat(QFile::encodeName(trashPath).constData(), &entry) == 0);
    const QVariantMap record{{QStringLiteral("path"), path}, {QStringLiteral("trashPath"), trashPath},
                             {QStringLiteral("device"), QString::number(qulonglong(entry.st_dev))},
                             {QStringLiteral("inode"), QString::number(qulonglong(entry.st_ino))},
                             {QStringLiteral("stamp"), QStringLiteral("%1:%2.%3:%4.%5")
                                  .arg(qlonglong(entry.st_size))
                                  .arg(qlonglong(entry.st_mtim.tv_sec)).arg(qlonglong(entry.st_mtim.tv_nsec))
                                  .arg(qlonglong(entry.st_ctim.tv_sec)).arg(qlonglong(entry.st_ctim.tv_nsec))}};
    const TrashRestore::Result result = TrashRestore::restore(record);
    QVERIFY2(result.ok, qPrintable(result.message));
    QCOMPARE(readFile(path), QByteArray("volume"));
    QVERIFY(!QFileInfo::exists(trashPath));
    QVERIFY(!QFileInfo::exists(trashInfoFor(trashPath)));

    // A trashed symlink comes back as the symlink, still pointing at its file.
    const QString alias = dir.filePath(QStringLiteral("alias.jpg"));
    QVERIFY(QFile::link(path, alias));
    ActionLauncher launcher;
    const QVariantMap linkRecord = launcher.trashCaptured(launcher.captureFileAction(alias, path));
    QVERIFY(!linkRecord.isEmpty());
    QVERIFY(!QFileInfo(alias).isSymLink());
    QVERIFY(QFileInfo::exists(path));
    const TrashRestore::Result linkResult = TrashRestore::restore(linkRecord);
    QVERIFY2(linkResult.ok, qPrintable(linkResult.message));
    QVERIFY(QFileInfo(alias).isSymLink());
    QCOMPARE(QFileInfo(alias).symLinkTarget(), path);
  }

  void trashUndoOfABatchRestoresWhatItCan() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString first = dir.filePath(QStringLiteral("first.png"));
    const QString second = dir.filePath(QStringLiteral("second.png"));
    QVERIFY(writeFile(first, "first"));
    QVERIFY(writeFile(second, "second"));
    ActionLauncher launcher;
    const QVariantList records{launcher.trashCaptured(launcher.captureFileAction(first)),
                               launcher.trashCaptured(launcher.captureFileAction(second))};
    AppSettings settings;
    QVERIFY(settings.pushTrashUndo(records) > 0);
    QCOMPARE(settings.undo(), QStringLiteral("Restored 2 items"));
    QCOMPARE(readFile(first), QByteArray("first"));
    QCOMPARE(readFile(second), QByteArray("second"));

    const QVariantList again{launcher.trashCaptured(launcher.captureFileAction(first)),
                             launcher.trashCaptured(launcher.captureFileAction(second))};
    QVERIFY(writeFile(second, "taken"));
    QSignalSpy restored(&settings, &AppSettings::trashRestored);
    QVERIFY(settings.pushTrashUndo(again) > 0);
    QCOMPARE(settings.undo(), QStringLiteral("Restored 1 of 2 items. Another file is already named "
                                             "second.png. The trashed one is still in the Trash"));
    QCOMPARE(readFile(first), QByteArray("first"));
    QCOMPARE(readFile(second), QByteArray("taken"));
    QCOMPARE(restored.size(), 1);
    QCOMPARE(restored.first().at(0).toList().size(), 1);
    // The refused file stays undoable once its name is free again.
    QVERIFY(settings.canUndo());
    QVERIFY(QFile::remove(second));
    QCOMPARE(settings.undo(), QStringLiteral("Restored second.png"));
    QCOMPARE(readFile(second), QByteArray("second"));
    QVERIFY(!settings.canUndo());
  }

  void trashUndoRestoresHardLinksTrashedTogether() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString first = dir.filePath(QStringLiteral("first.png"));
    const QString second = dir.filePath(QStringLiteral("second.png"));
    QVERIFY(writeFile(first, "shared"));
    QVERIFY(::link(QFile::encodeName(first).constData(), QFile::encodeName(second).constData()) == 0);
    ActionLauncher launcher;
    // Trashing the second name changes the inode's change time, which the
    // first record must tolerate.
    const QVariantList records{launcher.trashCaptured(launcher.captureFileAction(first)),
                               launcher.trashCaptured(launcher.captureFileAction(second))};
    AppSettings settings;
    QVERIFY(settings.pushTrashUndo(records) > 0);
    QCOMPARE(settings.undo(), QStringLiteral("Restored 2 items"));
    QCOMPARE(readFile(first), QByteArray("shared"));
    QCOMPARE(readFile(second), QByteArray("shared"));
  }

  // The kept file reached by another path, as a bind mount or a symlinked
  // folder gives it, is the same directory entry and is never moved, even
  // though its bytes are identical.
  void duplicateCleanupNeverMovesTheKeptFileThroughAnotherPath() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString kept = dir.filePath(QStringLiteral("kept.png"));
    QVERIFY(writeFile(kept, "same bytes"));
    QVERIFY(QFile::link(dir.path(), dir.filePath(QStringLiteral("alias"))));
    const QString alias = dir.filePath(QStringLiteral("alias/kept.png"));
    ActionLauncher launcher;
    const QVariantMap keep = launcher.captureFileAction(kept);
    const QVariantMap other = launcher.captureFileAction(alias);
    QVERIFY(!keep.isEmpty() && !other.isEmpty());
    QVERIFY(keep.value(QStringLiteral("path")) != other.value(QStringLiteral("path")));
    QSignalSpy finished(&launcher, &ActionLauncher::duplicateCleanupFinished);
    launcher.moveDuplicateCopiesToTrash(keep, {other});
    QTRY_COMPARE(finished.size(), 1);
    QCOMPARE(finished.first().at(0).toInt(), 0);
    QCOMPARE(finished.first().at(1).toStringList(), QStringList{alias});
    QCOMPARE(readFile(kept), QByteArray("same bytes"));
  }

  // Keeping one of a similar set moves the others on a worker as one undo
  // step, and skips the kept file however it was reached.
  void keepOneMovesOnlyTheOtherPicturesToTrash() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString kept = dir.filePath(QStringLiteral("kept.png"));
    const QString smaller = dir.filePath(QStringLiteral("smaller.png"));
    QVERIFY(writeFile(kept, "kept picture"));
    QVERIFY(writeFile(smaller, "smaller picture"));
    QVERIFY(QFile::link(dir.path(), dir.filePath(QStringLiteral("alias"))));
    const QString alias = dir.filePath(QStringLiteral("alias/kept.png"));
    ActionLauncher launcher;
    const QVariantMap keep = launcher.captureFileAction(kept);
    QSignalSpy finished(&launcher, &ActionLauncher::keepOneFinished);
    launcher.keepOneMoveOthersToTrash(
        keep, {launcher.captureFileAction(alias), launcher.captureFileAction(smaller)});
    QTRY_COMPARE(finished.size(), 1);
    QCOMPARE(finished.first().at(0).toInt(), 1);
    QCOMPARE(finished.first().at(1).toStringList(), QStringList{alias});
    QCOMPARE(readFile(kept), QByteArray("kept picture"));
    QVERIFY(!QFileInfo::exists(smaller));
    AppSettings settings;
    QVERIFY(settings.pushTrashUndo(finished.first().at(2).toList()) > 0);
    QCOMPARE(settings.undo(), QStringLiteral("Restored smaller.png"));
    QCOMPARE(readFile(smaller), QByteArray("smaller picture"));

    // A kept picture that changed behind the prompt stops the whole step.
    QVERIFY(writeFile(kept, "edited since"));
    finished.clear();
    launcher.keepOneMoveOthersToTrash(keep, {launcher.captureFileAction(smaller)});
    QTRY_COMPARE(finished.size(), 1);
    QCOMPARE(finished.first().at(0).toInt(), 0);
    QVERIFY(QFileInfo::exists(smaller));
  }

  void duplicateCleanupReportsUndoRecords() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString kept = dir.filePath(QStringLiteral("kept.png"));
    const QString copy = dir.filePath(QStringLiteral("copy.png"));
    QVERIFY(writeFile(kept, "same bytes"));
    QVERIFY(writeFile(copy, "same bytes"));
    ActionLauncher launcher;
    QVariantMap copyTarget = launcher.captureFileAction(copy);
    copyTarget.insert(QStringLiteral("viewedPath"), copy);
    QSignalSpy finished(&launcher, &ActionLauncher::duplicateCleanupFinished);
    launcher.moveDuplicateCopiesToTrash(launcher.captureFileAction(kept), {copyTarget});
    QTRY_COMPARE(finished.size(), 1);
    QCOMPARE(finished.first().at(0).toInt(), 1);
    const QVariantList trashed = finished.first().at(2).toList();
    QCOMPARE(trashed.size(), 1);
    QCOMPARE(trashed.first().toMap().value(QStringLiteral("viewedPath")).toString(), copy);
    QVERIFY(!QFileInfo::exists(copy));
    AppSettings settings;
    QVERIFY(settings.pushTrashUndo(trashed) > 0);
    QCOMPARE(settings.undo(), QStringLiteral("Restored copy.png"));
    QCOMPARE(readFile(copy), QByteArray("same bytes"));
  }

  void undoRestoresThePreviousMarks() {
    const QString path = QStringLiteral("/tmp/omaroll-undo-%1.png")
                             .arg(QRandomGenerator::global()->generate());
    AppSettings settings;
    settings.setFavorite({path}, false);
    settings.setRating({path}, 0);
    settings.setCaption(path, QString());
    settings.setHidden({path}, false);
    while (settings.canUndo()) {
      settings.undo();
    }
    QVERIFY(!settings.canUndo());

    settings.setRating({path}, 4);
    settings.setFavorite({path}, true);
    settings.toggleHidden(path);
    settings.setCaption(path, QStringLiteral("note"));
    QCOMPARE(settings.rating(path), 4);
    QVERIFY(settings.isFavorite(path));
    QVERIFY(settings.isHidden(path));
    QCOMPARE(settings.caption(path), QStringLiteral("note"));

    // Undo newest first, one action at a time.
    settings.undo();
    QCOMPARE(settings.caption(path), QString());
    settings.undo();
    QVERIFY(!settings.isHidden(path));
    settings.undo();
    QVERIFY(!settings.isFavorite(path));
    settings.undo();
    QCOMPARE(settings.rating(path), 0);
    QVERIFY(!settings.canUndo());

    settings.setFavorite({path}, false);
    settings.setRating({path}, 0);
    settings.setCaption(path, QString());
    settings.setHidden({path}, false);
    while (settings.canUndo()) {
      settings.undo();
    }
  }

  void marksFollowAnExternalMoveThroughAScan() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    for (const char* name : {"OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR", "OMARCHY_SCREENRECORD_DIR",
                             "XDG_PICTURES_DIR", "XDG_VIDEOS_DIR"}) {
      QVERIFY(qputenv(name, dir.path().toUtf8()));
    }
    const QString original = dir.filePath(QStringLiteral("scan-moved.png"));
    QVERIFY(QImage(48, 32, QImage::Format_RGB32).save(original, "PNG"));

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QTRY_VERIFY_WITH_TIMEOUT(model.rowCount() >= 1, 5000);
    settings.setFavorite({original}, true);

    const QString moved = dir.filePath(QStringLiteral("scan-moved-again.png"));
    QVERIFY(QFile::rename(original, moved));
    model.refresh();
    // The scan's reconcile step, not the caller, has to carry the mark.
    QTRY_VERIFY_WITH_TIMEOUT(settings.isFavorite(moved), 5000);
    QVERIFY(!settings.isFavorite(original));
    settings.setFavorite({moved}, false);
  }

  void permanentDeleteConfirmationDefaultsOnAndOptOutPersists() {
    AppSettings settings;
    QVERIFY(settings.confirmPermanentDelete());
    const auto restore = qScopeGuard([&] { settings.setConfirmPermanentDelete(true); });
    QSignalSpy changed(&settings, &AppSettings::confirmPermanentDeleteChanged);
    settings.setConfirmPermanentDelete(false);
    QCOMPARE(changed.size(), 1);
    AppSettings reloaded;
    QVERIFY(!reloaded.confirmPermanentDelete());
    settings.setConfirmPermanentDelete(true);
    QCOMPARE(changed.size(), 2);
    AppSettings restored;
    QVERIFY(restored.confirmPermanentDelete());
  }

  void slideshowOptionsPersistAndClamp() {
    AppSettings settings;
    settings.setSlideshowIntervalSeconds(8);
    settings.setSlideshowShuffle(true);

    AppSettings reloaded;
    QCOMPARE(reloaded.slideshowIntervalSeconds(), 8);
    QVERIFY(reloaded.slideshowShuffle());

    reloaded.setSlideshowIntervalSeconds(0);
    QCOMPARE(reloaded.slideshowIntervalSeconds(), 2);
    reloaded.setSlideshowIntervalSeconds(1000);
    QCOMPARE(reloaded.slideshowIntervalSeconds(), 20);

    reloaded.setSlideshowIntervalSeconds(4);
    reloaded.setSlideshowShuffle(false);
  }

  void videoPlaybackPreferencesAndResumePersist() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString movie = dir.filePath(QStringLiteral("movie.mp4"));
    QFile file(movie);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("video identity");
    file.close();
    AppSettings settings;
    settings.setVideoVolume(0.35);
    settings.setVideoMuted(true);
    settings.setVideoPosition(movie, 125000);
    QCOMPARE(settings.videoPosition(movie), 125000);

    // A spot at the very start is not worth offering; storing one below the
    // threshold clears an existing marker.
    const QString clip = movie + QStringLiteral(".short");
    settings.setVideoPosition(clip, 1200);
    QCOMPARE(settings.videoPosition(clip), 0);
    settings.setVideoPosition(movie, 900);
    QCOMPARE(settings.videoPosition(movie), 0);
    settings.setVideoPosition(movie, 42000);

    AppSettings reloaded;
    QVERIFY(qAbs(reloaded.videoVolume() - 0.35) < 0.001);
    QVERIFY(reloaded.videoMuted());
    QCOMPARE(reloaded.videoPosition(movie), 42000);

    reloaded.clearVideoPosition(movie);
    QCOMPARE(reloaded.videoPosition(movie), 0);

    reloaded.setVideoVolume(0.8);
    reloaded.setVideoMuted(false);
    reloaded.setVideoPosition(movie, 0);
  }

  void videoResumeRejectsReplacementAndKeepsCertainRenames() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("movie.mp4"));
    const auto write = [](const QString& target, const QByteArray& bytes) {
      QFile file(target);
      return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
    };
    QVERIFY(write(path, "original"));
    AppSettings settings;
    settings.setVideoPosition(path, 9000);
    const QString identity = settings.videoIdentity(path);
    const QString renamed = dir.filePath(QStringLiteral("renamed.mp4"));
    QVERIFY(QFile::rename(path, renamed));
    QCOMPARE(settings.videoPosition(renamed), 9000);
    QVERIFY(write(renamed, "in-place replacement"));
    QCOMPARE(settings.videoPosition(renamed), 0);
    settings.setVideoPosition(renamed, 9000, identity);
    QCOMPARE(settings.videoPosition(renamed), 0);
    settings.setVideoPosition(renamed, 10000);
    const QString replacement = dir.filePath(QStringLiteral("replacement.mp4"));
    QVERIFY(write(replacement, "atomic replacement"));
    QVERIFY(QFile::remove(renamed));
    QVERIFY(QFile::rename(replacement, renamed));
    QCOMPARE(settings.videoPosition(renamed), 0);
    QSettings legacy;
    legacy.setValue(QStringLiteral("playback/positions"), QVariantMap{{renamed, 11000}});
    legacy.sync();
    AppSettings reloaded;
    QCOMPARE(reloaded.videoPosition(renamed), 0);
  }

  void externalSubtitlesIndexLongOverlapsAndReload() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("long.srt"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("1\n00:00:00,000 --> 20:00:00,000\nLong overlap\n\n");
    for (int i = 1; i <= 20000; ++i) {
      file.write(QStringLiteral("%1\n%2.000 --> %2.500\nCue %1\n\n")
                     .arg(i).arg(i * 2).toUtf8());
    }
    file.close();
    SubtitleIndex subtitles;
    QCOMPARE(subtitles.cueCount(path), 0); // Loading never waits on parsing.
    // A sanitizer build takes several seconds over 20,000 cues; wait for the
    // parsed index rather than guessing how long that takes.
    QVERIFY(QTest::qWaitFor([&] { return subtitles.cueCount(path) == 20001; }, 60000));
    QCOMPARE(subtitles.textAt(path, 40000000), QStringLiteral("Long overlap\nCue 20000"));
    QCOMPARE(subtitles.textAt(path, 2000), QStringLiteral("Long overlap\nCue 1"));
    QCOMPARE(subtitles.textAt(path, 40000501), QStringLiteral("Long overlap"));
    const int revision = subtitles.revision();
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write("1\n00:00:01,000 --> 00:00:02,000\nChanged\n\n");
    file.close();
    QTRY_VERIFY(subtitles.revision() > revision);
    QTRY_COMPARE(subtitles.textAt(path, 1500), QStringLiteral("Changed"));
    const QString replacement = dir.filePath(QStringLiteral("new.srt"));
    QFile next(replacement);
    QVERIFY(next.open(QIODevice::WriteOnly));
    next.write("1\n00:00:01,000 --> 00:00:02,000\nReplaced\n\n");
    next.close();
    QVERIFY(QFile::remove(path));
    QVERIFY(QFile::rename(replacement, path));
    QTRY_COMPARE(subtitles.textAt(path, 1500), QStringLiteral("Replaced"));
  }

  void externalSubtitlesParseAndAnswerByPosition() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString video = dir.filePath(QStringLiteral("clip.mp4"));
    {
      QFile file(video);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write("not really a video");
    }
    const QString srt = dir.filePath(QStringLiteral("clip.srt"));
    {
      QFile file(srt);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write(
          "1\n00:00:01,000 --> 00:00:03,500\nHello <i>world</i>\n\n"
          "2\n00:00:04,000 --> 00:00:05,000\nSecond line\nsecond row\n\n");
    }
    const QString vtt = dir.filePath(QStringLiteral("clip.en.vtt"));
    {
      QFile file(vtt);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write("WEBVTT\n\nNOTE ignore me\n\n00:01.000 --> 00:02.000\nVTT cue\n\n");
    }

    SubtitleIndex subtitles;
    const QStringList files = subtitles.files(video);
    QCOMPARE(files.size(), 2);
    QVERIFY(files.contains(srt));
    QVERIFY(files.contains(vtt));

    QCOMPARE(subtitles.label(srt), QStringLiteral("Subtitles"));
    QCOMPARE(subtitles.label(vtt), QStringLiteral("English"));
    QTRY_COMPARE(subtitles.cueCount(srt), 2);

    // Markup is stripped, cues answer at their boundaries, and the gap between
    // cues is silent.
    QCOMPARE(subtitles.textAt(srt, 2000), QStringLiteral("Hello world"));
    QCOMPARE(subtitles.textAt(srt, 3500), QStringLiteral("Hello world"));
    QCOMPARE(subtitles.textAt(srt, 3600), QString());
    QCOMPARE(subtitles.textAt(srt, 4200), QStringLiteral("Second line\nsecond row"));

    // A WebVTT cue with no hours, and its note skipped.
    QTRY_COMPARE(subtitles.textAt(vtt, 1500), QStringLiteral("VTT cue"));
    QCOMPARE(subtitles.textAt(vtt, 2500), QString());
  }

  // Fuzzer finding: an hour count near the qint64 limit overflowed while it
  // was converted to milliseconds (UBSan signed-integer-overflow).
  void subtitleTimestampsPastTheMillisecondRangeAreSkipped() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString video = dir.filePath(QStringLiteral("clip.mp4"));
    {
      QFile file(video);
      QVERIFY(file.open(QIODevice::WriteOnly));
    }
    const QString srt = dir.filePath(QStringLiteral("clip.srt"));
    {
      QFile file(srt);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write("1\n9223372036854775807:00:00,000 --> 9223372036854775807:00:01,000\nOverflow\n\n"
                 "2\n00:00:00:2562047788015:00,000 --> 00:00:01,000\nToo many fields\n\n"
                 "3\n2562047788016:00:00,000 --> 2562047788016:00:01,000\nPast milliseconds\n\n"
                 "4\n00:00:01,000 --> 00:00:02,000\nKept\n\n");
    }
    SubtitleIndex subtitles;
    QVERIFY(subtitles.files(video).contains(srt));
    QTRY_COMPARE(subtitles.cueCount(srt), 1);
    QCOMPARE(subtitles.textAt(srt, 1500), QStringLiteral("Kept"));
  }

  void externalSubtitlesIgnoreUnrelatedSidecars() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString video = dir.filePath(QStringLiteral("movie.mp4"));
    {
      QFile file(video);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write("x");
    }
    for (const char* name : {"movie2.srt", "other.srt", "movie.txt"}) {
      QFile file(dir.filePath(QLatin1String(name)));
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write("1\n00:00:00,000 --> 00:00:01,000\nx\n\n");
    }
    SubtitleIndex subtitles;
    QVERIFY(subtitles.files(video).isEmpty());
  }

  void pdfReplacementInvalidatesDetails() {
    if (!PdfSupport::available()) {
      QSKIP("Poppler is not installed");
    }
    QTemporaryDir dir;
    const QString source = QFINDTESTDATA("fixtures/pdf/text-page.pdf");
    const QString path = dir.filePath(QStringLiteral("document.pdf"));
    QVERIFY(QFile::copy(source, path));
    PdfInspector inspector;
    inspector.inspect(path);
    QTRY_COMPARE(inspector.pageCount(), 1);
    const QString next = dir.filePath(QStringLiteral("next.pdf"));
    QVERIFY(QFile::copy(QFINDTESTDATA("fixtures/pdf/letter-pages.pdf"), next));
    QVERIFY(QFile::rename(path, dir.filePath(QStringLiteral("old.pdf"))));
    QVERIFY(QFile::rename(next, path));
    inspector.inspect(path);
    QTRY_COMPARE(inspector.pageCount(), 2);
    QVERIFY(inspector.error().isEmpty());

    inspector.clear();
    QCOMPARE(inspector.pageCount(), 0);
    QVERIFY(inspector.path().isEmpty());
  }


  void pdfTallPageHasBoundedRaster() {
    if (!PdfSupport::available()) {
      QSKIP("Poppler is not installed");
    }
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("tall.pdf"));
    {
      QPdfWriter writer(path);
      writer.setPageSize(QPageSize(QSizeF(50, 5000), QPageSize::Millimeter));
      QPainter painter(&writer);
      painter.fillRect(QRect(0, 0, 200, 1000), Qt::red);
    }
    const QImage image = PdfSupport::renderPage(path, 1, QSize(3000, 0));
    QVERIFY(!image.isNull());
    QVERIFY(image.height() <= 3840);
    QVERIFY(image.width() < 3000);
    QVERIFY(qint64(image.width()) * image.height() <= PdfSupport::kPixelLimit);
    const QImage square = PdfSupport::renderPage(QFINDTESTDATA("fixtures/pdf/text-page.pdf"), 1,
                                               QSize(3840, 3840));
    QVERIFY(!square.isNull());
    QVERIFY(qint64(square.width()) * square.height() <= PdfSupport::kPixelLimit);
  }

  void pdfRotatedPageKeepsItsFitWidth() {
    if (!PdfSupport::available()) {
      QSKIP("Poppler is not installed");
    }
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("rotated.pdf"));
    QByteArray pdf("%PDF-1.4\n");
    const QList<QByteArray> objects{
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Rotate 90 /Resources << >> >>",
      "<< /Title (metadata\\nPage 1 size: 1 x 1\\nPage 1 rot: 0) >>"
    };
    QList<int> offsets;
    for (const auto& object : objects) {
      offsets.append(pdf.size());
      pdf += QByteArray::number(offsets.size()) + " 0 obj\n" + object + "\nendobj\n";
    }
    const int xref = pdf.size();
    pdf += "xref\n0 5\n0000000000 65535 f \n";
    for (const int offset : offsets) {
      pdf += QByteArray::number(offset).rightJustified(10, '0') + " 00000 n \n";
    }
    pdf += "trailer\n<< /Size 5 /Root 1 0 R /Info 4 0 R >>\nstartxref\n" + QByteArray::number(xref) + "\n%%EOF\n";
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(pdf), pdf.size());
    file.close();
    const QImage image = PdfSupport::renderPage(path, 1, QSize(600, 0));
    QVERIFY(!image.isNull());
    QCOMPARE(image.width(), 600);
    QVERIFY(image.height() < image.width());
    QVERIFY(qAbs(qreal(image.height()) / image.width() - 612.0 / 792.0) < 0.01);
  }

  void nativeClipboardRejectsFailedOffers_data() {
    QTest::addColumn<QByteArray>("failure");
    QTest::newRow("nonzero") << QByteArray("exit 4\n");
    QTest::newRow("crash") << QByteArray("kill -KILL $$\n");
    QTest::newRow("timeout") << QByteArray("exec /bin/sleep 10\n");
  }

  void nativeClipboardRejectsFailedOffers() {
    QFETCH(QByteArray, failure);
    QTemporaryDir dir;
    QFile helper(dir.filePath(QStringLiteral("wl-copy")));
    QVERIFY(helper.open(QIODevice::WriteOnly));
    helper.write("#!/bin/sh\n/bin/cat >/dev/null\n");
    helper.write(failure);
    helper.close();
    QVERIFY(helper.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    const QByteArray oldPath = qgetenv("PATH");
    const auto restore = qScopeGuard([&] { qputenv("PATH", oldPath); });
    qputenv("PATH", dir.path().toUtf8() + ':' + oldPath);
    QGuiApplication::clipboard()->setText(QStringLiteral("unchanged"));
    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(Qt::red);
    QVERIFY(!ClipboardImage::offer(image));
    QVERIFY(!ClipboardText::offer(QStringLiteral("text")));
    QCOMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("unchanged"));
    if (failure.startsWith("exit")) {
      ImageEditor editor;
      QSignalSpy imageCopied(&editor, &ImageEditor::copied);
      QSignalSpy imageFailed(&editor, &ImageEditor::failed);
      const QString path = dir.filePath(QStringLiteral("region.png"));
      QVERIFY(image.save(path));
      editor.copyRegion(path, 0, false, false, 0, 0, 0, 1, 1);
      QTRY_COMPARE(imageFailed.size(), 1);
      QCOMPARE(imageCopied.size(), 0);
    }
  }

  void nativeClipboardFallbackRunsOnGuiThread() {
    QTemporaryDir dir;
    const QByteArray oldPath = qgetenv("PATH");
    const auto restore = qScopeGuard([&] { qputenv("PATH", oldPath); });
    qputenv("PATH", dir.path().toUtf8()); // no persistent helper
    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(Qt::green);
    bool guiThread = true;
    const auto connection = connect(QGuiApplication::clipboard(), &QClipboard::dataChanged,
        QGuiApplication::clipboard(), [&] { guiThread &= QThread::currentThread() == qApp->thread(); },
        Qt::DirectConnection);
    const auto disconnect = qScopeGuard([&] { QObject::disconnect(connection); });
    auto offered = std::async(std::launch::async, [image] { return ClipboardImage::offer(image); });
    QTRY_VERIFY(offered.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready);
    QVERIFY(offered.get());
    QVERIFY(guiThread);
    QCOMPARE(QGuiApplication::clipboard()->image(), image);
  }

  void nativeClipboardFallbackCancelsWithoutGuiEvents() {
    QTemporaryDir dir;
    const QByteArray oldPath = qgetenv("PATH");
    const auto restore = qScopeGuard([&] { qputenv("PATH", oldPath); });
    qputenv("PATH", dir.path().toUtf8());
    QGuiApplication::clipboard()->setText(QStringLiteral("unchanged"));
    auto offered = std::async(std::launch::async, [] {
      return ClipboardText::offer(QStringLiteral("late offer"));
    });
    // Deliberately stop servicing GUI events, as happens during shutdown.
    QVERIFY(offered.wait_for(std::chrono::milliseconds(1500)) == std::future_status::ready);
    QVERIFY(!offered.get());
    QCoreApplication::processEvents();
    QCOMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("unchanged"));
  }

  void trackedExportStopsDescendantsOnClose() {
    QTemporaryDir dir;
    const QString pidPath = dir.filePath(QStringLiteral("child.pid"));
    const QString output = dir.filePath(QStringLiteral("output"));
    auto launcher = std::make_unique<ActionLauncher>();
    QVERIFY(launcher->runTracked(QStringLiteral("sh"),
        {QStringLiteral("-c"),
         QStringLiteral("/bin/sh -c 'trap \"\" TERM; echo $$ > \"$1\"; exec /bin/sleep 30' child \"$1\" & wait"),
         QStringLiteral("helper"), pidPath}, {}, output));
    QTRY_VERIFY(QFileInfo(pidPath).size() > 0);
    QFile pidFile(pidPath);
    QVERIFY(pidFile.open(QIODevice::ReadOnly));
    const qint64 pid = pidFile.readAll().trimmed().toLongLong();
    QVERIFY(pid > 0);
    const auto cleanup = qScopeGuard([&] { ::kill(pid, SIGKILL); });
    QVERIFY(::kill(pid, 0) == 0);
    QElapsedTimer elapsed;
    elapsed.start();
    launcher.reset();
    QVERIFY(elapsed.elapsed() < 3000);
    const auto stopped = [&] {
      QFile state(QStringLiteral("/proc/%1/stat").arg(pid));
      if (!state.open(QIODevice::ReadOnly)) return true;
      return state.readAll().split(' ').value(2) == "Z";
    };
    QTRY_VERIFY(stopped());
  }

  void pdfPageRenderTakesAnOpenDimension() {
    const QString page = QFINDTESTDATA("fixtures/pdf/text-page.pdf");
    // A missing fixture is a broken checkout, not a reason to report this
    // passing: the assertions below are the only coverage of the page words.
    QVERIFY(!page.isEmpty());
    if (!PdfSupport::available()) {
      QSKIP("Poppler is not installed");
    }

    // A page drawn in a column is asked for by width, and takes its own height.
    const QImage wide = PdfSupport::renderPage(page, 1, QSize(600, 0));
    QVERIFY(!wide.isNull());
    QCOMPARE(wide.width(), 600);
    QVERIFY(wide.height() > wide.width()); // the fixture page is portrait

    const QImage tall = PdfSupport::renderPage(page, 1, QSize(0, 500));
    QVERIFY(!tall.isNull());
    QCOMPARE(tall.height(), 500);
    QVERIFY(tall.width() < tall.height());

    // A request for a box still fits inside it.
    const QImage box = PdfSupport::renderPage(page, 1, QSize(400, 400));
    QVERIFY(!box.isNull());
    QVERIFY(box.width() <= 400 && box.height() <= 400);
    QCOMPARE(qMax(box.width(), box.height()), 400);
  }

  void addingOverAnUnavailableAlbumEntryReplacesIt() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("out.png"));
    QImage(32, 32, QImage::Format_RGB32).save(path);

    AppSettings settings;
    QVERIFY(settings.createAlbum(QStringLiteral("Replace")));
    QVERIFY(settings.addToAlbum(QStringLiteral("Replace"), {path}));
    QVERIFY(QFile::remove(path));
    settings.reconcileAlbums({});
    QCOMPARE(settings.unavailableAlbumItemCount(QStringLiteral("Replace")), 1);

    // A different file lands at the same name and is added again.
    QImage(48, 48, QImage::Format_RGB32).save(path);
    QVERIFY(settings.addToAlbum(QStringLiteral("Replace"), {path}));
    QCOMPARE(settings.albumItemCount(QStringLiteral("Replace")), 1);
    QCOMPARE(settings.unavailableAlbumItemCount(QStringLiteral("Replace")), 0);
    settings.deleteAlbum(QStringLiteral("Replace"));
  }

  void themeIgnoresUnrelatedWritesBesideItsState() {
    QTemporaryDir state;
    QTemporaryDir config;
    QVERIFY(state.isValid());
    QVERIFY(config.isValid());
    const QString root = state.filePath(QStringLiteral("omarchy/current"));
    QVERIFY(QDir().mkpath(root + QStringLiteral("/theme")));
    QFile colors(root + QStringLiteral("/theme/colors.toml"));
    QVERIFY(colors.open(QIODevice::WriteOnly | QIODevice::Text));
    colors.write("mode = \"dark\"\nbackground = \"#101820\"\nforeground = "
                 "\"#f0f0f0\"\n");
    colors.close();

    OmarchyTheme theme(state.path(), config.path());
    QSignalSpy changed(&theme, &OmarchyTheme::themeChanged);

    // What omarchy-shell does on every copy: an atomic write beside the theme.
    QFile history(state.filePath(QStringLiteral("omarchy/clipboard-history.json.tmp")));
    QVERIFY(history.open(QIODevice::WriteOnly));
    history.write("[]");
    history.close();
    QVERIFY(QFile::rename(history.fileName(),
                          state.filePath(QStringLiteral("omarchy/clipboard-history.json"))));
    QTest::qWait(400);
    QCOMPARE(changed.size(), 0);

    // A real change still lands.
    QTest::qWait(20);
    QVERIFY(colors.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
    colors.write("mode = \"dark\"\nbackground = \"#202020\"\nforeground = "
                 "\"#f0f0f0\"\n");
    colors.close();
    QTRY_COMPARE_WITH_TIMEOUT(changed.size(), 1, 1500);
    QCOMPARE(theme.background(), QColor(QStringLiteral("#202020")));
  }

  void classifiesOmarchyScreenshot() {
    CaptureRecord::Kind kind = CaptureRecord::Picture;
    QDateTime captured;
    QVERIFY(CaptureScanner::classifyByName(QStringLiteral("screenshot-2026-08-31_23-26-39.png"),
                                           kind, captured));
    QCOMPARE(kind, CaptureRecord::Screenshot);
    QCOMPARE(captured.date(), QDate(2026, 8, 31));
    QCOMPARE(captured.time(), QTime(23, 26, 39));
  }

  void classifiesOmarchyRecording() {
    CaptureRecord::Kind kind = CaptureRecord::Picture;
    QDateTime captured;
    QVERIFY(CaptureScanner::classifyByName(
        QStringLiteral("screenrecording-2026-08-31_23-26-39.mp4"), kind, captured));
    QCOMPARE(kind, CaptureRecord::Recording);
    QCOMPARE(captured.time(), QTime(23, 26, 39));
  }

  void classifiesThirdPartyProducers_data() {
    QTest::addColumn<QString>("fileName");
    QTest::addColumn<int>("expected");

    QTest::newRow("grim") << "20260831_23h26m39s_grim.png" << int(CaptureRecord::Screenshot);
    QTest::newRow("flameshot") << "flameshot_2026-08-31.png" << int(CaptureRecord::Screenshot);
    QTest::newRow("gnome style") << "Screenshot from 2026-08-31.png"
                                 << int(CaptureRecord::Screenshot);
    QTest::newRow("obs") << "2026-08-31 23-26-39.mkv" << int(CaptureRecord::Recording);
    QTest::newRow("gsr") << "Video_2026-08-31.mp4" << int(CaptureRecord::Recording);
  }

  void classifiesThirdPartyProducers() {
    QFETCH(QString, fileName);
    QFETCH(int, expected);

    CaptureRecord::Kind kind = CaptureRecord::Picture;
    QDateTime captured;
    QVERIFY2(CaptureScanner::classifyByName(fileName, kind, captured),
             qPrintable(QStringLiteral("no pattern matched %1").arg(fileName)));
    QCOMPARE(int(kind), expected);
  }

  void ignoresUnrelatedNames() {
    CaptureRecord::Kind kind = CaptureRecord::Picture;
    QDateTime captured;
    QVERIFY(!CaptureScanner::classifyByName(QStringLiteral("holiday-photo.jpg"), kind, captured));
    QVERIFY(!CaptureScanner::classifyByName(QStringLiteral("IMG_4821.jpeg"), kind, captured));
  }

  // --- Traversal --------------------------------------------------------

  void scanAppliesDepthAndSkipRules() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const auto write = [&](const QString& relative) {
      const QString full = dir.filePath(relative);
      QDir().mkpath(QFileInfo(full).absolutePath());
      QImage image(4, 4, QImage::Format_RGB32);
      image.fill(Qt::red);
      QVERIFY(image.save(full, "PNG"));
    };

    write(QStringLiteral("top.png"));
    write(QStringLiteral("nested/one.png"));
    write(QStringLiteral("nested/deeper/two.png"));
    write(QStringLiteral(".hidden/secret.png"));
    write(QStringLiteral("thumbnails/cached.png"));

    // A dotfile at the top level is skipped too.
    write(QStringLiteral(".dotfile.png"));

    // Depth 1: only the top-level file.
    auto shallow =
        CaptureScanner::scan({{dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video}});
    QCOMPARE(shallow.size(), 1);
    QCOMPARE(shallow.first().fileName, QStringLiteral("top.png"));

    // Depth 2 reaches nested/ but not nested/deeper/, and never the skipped
    // directories at any depth.
    auto deeper =
        CaptureScanner::scan({{dir.path(), 2, CaptureRecord::Picture, CaptureRecord::Video}});
    QCOMPARE(deeper.size(), 2);

    QStringList names;
    for (const auto& record : deeper) {
      names << record.fileName;
    }
    std::sort(names.begin(), names.end());
    QCOMPARE(names, QStringList({QStringLiteral("one.png"), QStringLiteral("top.png")}));
  }

  void scanDeduplicatesAcrossOverlappingRoots() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(Qt::blue);
    QVERIFY(image.save(dir.filePath(QStringLiteral("shot.png")), "PNG"));

    // The same directory listed twice, which is exactly what happens when
    // OMARCHY_SCREENSHOT_DIR and XDG_PICTURES_DIR resolve to the same place.
    const auto records = CaptureScanner::scan({
        {dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video},
        {dir.path(), 4, CaptureRecord::Picture, CaptureRecord::Video},
    });
    QCOMPARE(records.size(), 1);
  }

  void scanRecursesPastAShallowerOverlappingRoot() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const auto write = [&](const QString& relative) {
      const QString full = dir.filePath(relative);
      QDir().mkpath(QFileInfo(full).absolutePath());
      QImage image(4, 4, QImage::Format_RGB32);
      image.fill(Qt::red);
      QVERIFY(image.save(full, "PNG"));
    };
    write(QStringLiteral("top.png"));
    write(QStringLiteral("albums/holiday.png"));

    // The default layout: the depth-1 screenshot root and the recursive
    // Pictures root are the same directory. The shallow one must not stop the
    // deep one from seeing the subfolder.
    const auto records = CaptureScanner::scan({
        {dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video},
        {dir.path(), 3, CaptureRecord::Picture, CaptureRecord::Video},
    });
    QCOMPARE(records.size(), 2);
  }

  // Special filesystem entries are not media. A FIFO with a picture's name
  // must never reach a decoder, which would block until a writer ever
  // appeared; a dangling link and a link to a directory are not files either.
  void scanSkipsSpecialAndDanglingEntries() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(Qt::red);
    QVERIFY(image.save(dir.filePath(QStringLiteral("photo.png")), "PNG"));
    QVERIFY(QDir().mkpath(dir.filePath(QStringLiteral("album.jpg"))));
    QVERIFY(image.save(dir.filePath(QStringLiteral("album.jpg/one.png")), "PNG"));

    QCOMPARE(::mkfifo(QFile::encodeName(dir.filePath(QStringLiteral("pipe.jpg"))).constData(), 0600),
             0);
    QVERIFY(QFile::link(QStringLiteral("/nonexistent/omaroll-target"),
                        dir.filePath(QStringLiteral("broken.png"))));
    QVERIFY(QFile::link(dir.filePath(QStringLiteral("album.jpg")),
                        dir.filePath(QStringLiteral("linked-album.jpg"))));

    const auto records =
        CaptureScanner::scan({{dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video}});
    QStringList names;
    for (const auto& record : records) {
      names << record.fileName;
    }
    QCOMPARE(names, QStringList{QStringLiteral("photo.png")});

    // Deeper, the directory's contents are reached once even though two
    // entries resolve to it, and still without the FIFO or the dangling link.
    QStringList deeper;
    for (const auto& record :
         CaptureScanner::scan({{dir.path(), 2, CaptureRecord::Picture, CaptureRecord::Video}})) {
      deeper << record.fileName;
    }
    std::sort(deeper.begin(), deeper.end());
    QCOMPARE(deeper, QStringList({QStringLiteral("one.png"), QStringLiteral("photo.png")}));
  }

  // A link that points back up the tree is followed once, not once per level.
  void scanFollowsALinkCycleOnlyOnce() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir().mkpath(dir.filePath(QStringLiteral("a"))));
    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(Qt::blue);
    QVERIFY(image.save(dir.filePath(QStringLiteral("a/one.png")), "PNG"));
    QVERIFY(QFile::link(dir.path(), dir.filePath(QStringLiteral("a/back"))));

    QStringList traversed;
    const auto records = CaptureScanner::scan(
        {{dir.path(), 4, CaptureRecord::Picture, CaptureRecord::Video}}, nullptr, &traversed);
    QCOMPARE(records.size(), 1);
    QCOMPARE(records.first().fileName, QStringLiteral("one.png"));
    // The root and a/ only; the cycle does not walk the same directory again.
    QCOMPARE(traversed.size(), 2);
  }

  // Unusual but legal names are ordinary entries, and each file keeps its own
  // identity rather than colliding on a shortened key.
  void scanKeepsUnicodeAndVeryLongNames() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(Qt::green);
    const QString unicode = QStringLiteral("caf\u00e9-\u2615.png");
    const QString longName = QString(200, QLatin1Char('n')) + QStringLiteral(".png");
    QVERIFY(image.save(dir.filePath(unicode), "PNG"));
    QVERIFY(image.save(dir.filePath(longName), "PNG"));

    const auto records =
        CaptureScanner::scan({{dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video}});
    QCOMPARE(records.size(), 2);
    QStringList names;
    for (const auto& record : records) {
      QVERIFY(!record.thumbnailVersion.isEmpty());
      names << record.fileName;
    }
    QVERIFY(names.contains(unicode));
    QVERIFY(names.contains(longName));
  }

  // An unreadable directory is skipped and an unreadable file still lists by
  // name; neither stops the scan or hangs a decode. Permission bits do not
  // constrain root, so this is skipped there.
  void scanSurvivesUnreadableEntries() {
    if (::geteuid() == 0) {
      QSKIP("permission bits do not apply to root");
    }
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(Qt::black);
    const QString sealedDir = dir.filePath(QStringLiteral("locked"));
    QVERIFY(QDir().mkpath(sealedDir));
    QVERIFY(image.save(dir.filePath(QStringLiteral("visible.png")), "PNG"));
    QVERIFY(image.save(sealedDir + QStringLiteral("/hidden.png"), "PNG"));
    const QString sealedFile = dir.filePath(QStringLiteral("sealed.png"));
    QVERIFY(image.save(sealedFile, "PNG"));

    QVERIFY(QFile::setPermissions(sealedDir, QFileDevice::Permissions()));
    QVERIFY(QFile::setPermissions(sealedFile, QFileDevice::Permissions()));
    const auto restore = qScopeGuard([&] {
      QFile::setPermissions(sealedDir,
                            QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
      QFile::setPermissions(sealedFile, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    });

    QStringList names;
    for (const auto& record :
         CaptureScanner::scan({{dir.path(), 2, CaptureRecord::Picture, CaptureRecord::Video}})) {
      names << record.fileName;
    }
    QVERIFY(names.contains(QStringLiteral("visible.png")));
    QVERIFY(!names.contains(QStringLiteral("hidden.png")));
    // Listed by extension without being opened, and its decode fails cleanly.
    QVERIFY(names.contains(QStringLiteral("sealed.png")));
    QVERIFY(ThumbnailCache::thumbnail(sealedFile, QSize(32, 32), 1.0).isNull());
  }

  void downloadsKeepTheirMedium() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(Qt::red);
    QVERIFY(image.save(dir.filePath(QStringLiteral("meme.png")), "PNG"));
    // The scanner never decodes, so a stand-in is enough to classify.
    QFile clip(dir.filePath(QStringLiteral("clip.mp4")));
    QVERIFY(clip.open(QIODevice::WriteOnly));
    clip.write("not really a video");
    clip.close();
    QFile phonePhoto(dir.filePath(QStringLiteral("phone.heic")));
    QVERIFY(phonePhoto.open(QIODevice::WriteOnly));
    phonePhoto.write("not really a photo");
    phonePhoto.close();
    QFile phoneClip(dir.filePath(QStringLiteral("phone.3gp")));
    QVERIFY(phoneClip.open(QIODevice::WriteOnly));
    phoneClip.write("not really a video");
    phoneClip.close();
    QFile document(dir.filePath(QStringLiteral("manual.pdf")));
    QVERIFY(document.open(QIODevice::WriteOnly));
    document.write("not really a PDF");
    document.close();

    const auto records =
        CaptureScanner::scan({{dir.path(), 1, CaptureRecord::Download, CaptureRecord::Download}});
    QCOMPARE(records.size(), 5);
    for (const auto& record : records) {
      QCOMPARE(record.kind, CaptureRecord::Download);
      // A downloaded clip still plays, scrubs and trims like a recording.
      QCOMPARE(record.isVideo(), CaptureScanner::isVideo(QFileInfo(record.path).suffix()));
      QCOMPARE(record.isDocument(),
               CaptureScanner::isDocument(QFileInfo(record.path).suffix()));
    }
  }

  void directOpenRecognizesEveryViewerMediumAndCommonImageFormat() {
    const QStringList images = {QStringLiteral("png"),  QStringLiteral("JPG"),
                                QStringLiteral("svg"),  QStringLiteral("svgz"),
                                QStringLiteral("ico"),  QStringLiteral("jxl"),
                                QStringLiteral("jp2"),  QStringLiteral("j2k"),
                                QStringLiteral("qoi"),  QStringLiteral("psd"),
                                QStringLiteral("dds"),  QStringLiteral("exr"),
                                QStringLiteral("tga")};
    for (const QString& suffix : images) {
      QVERIFY2(CaptureScanner::isImage(suffix), qPrintable(suffix));
      QVERIFY2(CaptureScanner::isSupported(suffix), qPrintable(suffix));
    }
    QVERIFY(CaptureScanner::isSupported(QStringLiteral("mkv")));
    QVERIFY(CaptureScanner::isSupported(QStringLiteral("PDF")));
    QVERIFY(!CaptureScanner::isSupported(QStringLiteral("txt")));

    const QList<QByteArray> decoders = QImageReader::supportedImageFormats();
    for (const QByteArray format : {QByteArray("svg"), QByteArray("ico"), QByteArray("jxl"),
                                    QByteArray("jp2"), QByteArray("qoi"), QByteArray("psd"),
                                    QByteArray("dds"), QByteArray("exr"), QByteArray("tga")}) {
      QVERIFY2(decoders.contains(format),
               qPrintable(QStringLiteral("missing image decoder for %1; found: %2")
                              .arg(QString::fromLatin1(format),
                                   QString::fromLatin1(decoders.join(',')))));
    }
  }

  // The real binary, end to end: a picture opens in the viewer without the
  // library, a plain second launch brings the library up in the same process,
  // another picture opens a second viewer beside the first, and the first is
  // asked for again. Nothing along the way may raise a QML error; which
  // window each request reaches is covered by the viewer tests.
  void executableOpensPicturesInTheViewerAndTheLibraryOnRequest_data() {
    QTest::addColumn<bool>("extensionless");
    QTest::newRow("with-extensions") << false;
    QTest::newRow("without-extensions") << true;
  }

  void executableOpensPicturesInTheViewerAndTheLibraryOnRequest() {
    QFETCH(bool, extensionless);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString first = dir.filePath(extensionless ? QStringLiteral("first # 1")
                                                    : QStringLiteral("first # 1.png"));
    const QString second = dir.filePath(extensionless ? QStringLiteral("second")
                                                     : QStringLiteral("second.jpg"));
    QImage picture(64, 48, QImage::Format_RGB32);
    picture.fill(Qt::darkCyan);
    QVERIFY(picture.save(first, "PNG"));
    QVERIFY(picture.save(second, "JPEG"));
    auto environment = QProcessEnvironment::systemEnvironment();
    for (const QString& name : {QStringLiteral("HOME"), QStringLiteral("XDG_CONFIG_HOME"),
                                QStringLiteral("XDG_DATA_HOME"), QStringLiteral("XDG_CACHE_HOME"),
                                QStringLiteral("XDG_PICTURES_DIR"), QStringLiteral("XDG_VIDEOS_DIR"),
                                QStringLiteral("XDG_DOWNLOAD_DIR"), QStringLiteral("OMASNAP_SCREENSHOT_DIR"), QStringLiteral("OMARCHY_SCREENSHOT_DIR"),
                                QStringLiteral("OMARCHY_SCREENRECORD_DIR")})
      environment.insert(name, dir.path());
    environment.insert(QStringLiteral("WAYLAND_DISPLAY"), QFileInfo(dir.path()).fileName());
    environment.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
    environment.insert(QStringLiteral("QT_QUICK_BACKEND"), QStringLiteral("software"));
    environment.insert(QStringLiteral("QT_QPA_PLATFORMTHEME"), QString());
    environment.insert(QStringLiteral("QT_FORCE_STDERR_LOGGING"), QStringLiteral("1"));
    const QString binary = QCoreApplication::applicationDirPath() + QStringLiteral("/omaroll");

    QProcess viewer;
    viewer.setProcessEnvironment(environment);
    viewer.setProcessChannelMode(QProcess::SeparateChannels);
    viewer.start(binary, {QStringLiteral("--"), first});
    QVERIFY(viewer.waitForStarted());
    const auto stop = qScopeGuard([&] {
      viewer.terminate();
      if (!viewer.waitForFinished(3000)) {
        viewer.kill();
        viewer.waitForFinished();
      }
    });
    QByteArray errors;
    const auto settle = [&] {
      QVERIFY2(!viewer.waitForFinished(1500), viewer.readAllStandardError().constData());
      errors += viewer.readAllStandardError();
    };
    settle();

    // Each later launch hands its request to the running process and exits.
    const auto forward = [&](const QStringList& arguments) {
      QProcess launch;
      launch.setProcessEnvironment(environment);
      launch.start(binary, arguments);
      QVERIFY(launch.waitForFinished(5000));
      QCOMPARE(launch.exitCode(), 0);
    };
    forward({});
    settle();
    forward({QStringLiteral("--"), second});
    settle();
    forward({QStringLiteral("--start=00:01.5"), QStringLiteral("--"), first, dir.filePath("skipped.txt")});
    settle();
    forward({QStringLiteral("--start"), QStringLiteral("0"), QStringLiteral("--"), second});
    settle();
    forward({QStringLiteral("--library"), QStringLiteral("--"), second});
    settle();

    for (const QByteArray& marker :
         {QByteArray("qrc:"), QByteArray("TypeError"), QByteArray("ReferenceError"),
          QByteArray("unsupported media file")}) {
      QVERIFY2(!errors.contains(marker), errors.constData());
    }
  }

  void executableAcceptsDirectPdfOpen() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString pdf = dir.filePath(QStringLiteral("document # 1.pdf"));
    {
      QPdfWriter writer(pdf);
      QPainter painter(&writer);
      QVERIFY(painter.isActive());
      painter.drawText(QPoint(100, 100), QStringLiteral("Direct PDF open"));
    }
    QProcess process;
    auto environment = QProcessEnvironment::systemEnvironment();
    // Keep settings, discovery, the instance socket and the window away from
    // any real user session, including when this test runs outside CTest.
    for (const QString& name : {QStringLiteral("HOME"), QStringLiteral("XDG_CONFIG_HOME"),
                                QStringLiteral("XDG_DATA_HOME"), QStringLiteral("XDG_CACHE_HOME"),
                                QStringLiteral("XDG_PICTURES_DIR"), QStringLiteral("XDG_VIDEOS_DIR"),
                                QStringLiteral("XDG_DOWNLOAD_DIR"), QStringLiteral("OMASNAP_SCREENSHOT_DIR"), QStringLiteral("OMARCHY_SCREENSHOT_DIR"),
                                QStringLiteral("OMARCHY_SCREENRECORD_DIR")})
      environment.insert(name, dir.path());
    environment.insert(QStringLiteral("WAYLAND_DISPLAY"), QFileInfo(dir.path()).fileName());
    environment.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
    environment.insert(QStringLiteral("QT_QUICK_BACKEND"), QStringLiteral("software"));
    environment.insert(QStringLiteral("QT_QPA_PLATFORMTHEME"), QString());
    environment.insert(QStringLiteral("QT_FORCE_STDERR_LOGGING"), QStringLiteral("1"));
    // No document viewer on this machine's lists either: the PDF stays here,
    // in the library, as it does where none is installed.
    environment.insert(QStringLiteral("XDG_DATA_DIRS"), dir.path());
    environment.insert(QStringLiteral("XDG_CONFIG_DIRS"), dir.path());
    process.setProcessEnvironment(environment);
    process.start(QCoreApplication::applicationDirPath() + QStringLiteral("/omaroll"), {pdf});
    QVERIFY(process.waitForStarted());
    const auto stop = qScopeGuard([&] {
      process.terminate();
      if (!process.waitForFinished(3000)) {
        process.kill();
        process.waitForFinished();
      }
    });
    QVERIFY2(!process.waitForFinished(1500), process.readAllStandardError().constData());
    QVERIFY(!process.readAllStandardError().contains("unsupported media file"));
  }

  // A PDF opened from the file manager goes to the document viewer, and the
  // launch gives PDFs back if Omaroll was still their default. When the
  // viewer cannot start, the PDF opens in the library rather than vanishing.
  void executableHandsAPdfToTheDocumentViewer() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString pdf = dir.filePath(QStringLiteral("report.pdf"));
    {
      QPdfWriter writer(pdf);
      QPainter painter(&writer);
      QVERIFY(painter.isActive());
      painter.drawText(QPoint(100, 100), QStringLiteral("Handed off"));
    }
    const auto write = [](const QString& path, const QByteArray& bytes) {
      QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
      QFile file(path);
      QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
      QCOMPARE(file.write(bytes), bytes.size());
    };
    // xdg-mime passes over defaults whose program is missing, so both run one.
    write(dir.filePath("applications/viewer.desktop"),
          "[Desktop Entry]\nType=Application\nName=Test Viewer\nExec=/usr/bin/true %U\n"
          "MimeType=application/pdf;\n");
    write(dir.filePath("applications/io.github.tsouth89.omaroll.desktop"),
          "[Desktop Entry]\nType=Application\nName=Omaroll\nExec=/usr/bin/true %F\n");
    write(dir.filePath("applications/mimeinfo.cache"), "[MIME Cache]\napplication/pdf=viewer.desktop;\n");
    write(dir.filePath("mimeapps.list"),
          "[Default Applications]\napplication/pdf=io.github.tsouth89.omaroll.desktop\n");
    const QString log = dir.filePath(QStringLiteral("gio.log"));
    write(dir.filePath("bin/gio"), "#!/bin/sh\nprintf '%s\\n' \"$@\" > \"$GIO_LOG\"\nexit ${GIO_EXIT:-0}\n");
    QVERIFY(QFile::setPermissions(dir.filePath("bin/gio"),
                                  QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));

    auto environment = QProcessEnvironment::systemEnvironment();
    for (const QString& name : {QStringLiteral("HOME"), QStringLiteral("XDG_CONFIG_HOME"),
                                QStringLiteral("XDG_DATA_HOME"), QStringLiteral("XDG_CACHE_HOME"),
                                QStringLiteral("XDG_DATA_DIRS"), QStringLiteral("XDG_CONFIG_DIRS"),
                                QStringLiteral("XDG_PICTURES_DIR"), QStringLiteral("XDG_VIDEOS_DIR"),
                                QStringLiteral("XDG_DOWNLOAD_DIR"), QStringLiteral("OMASNAP_SCREENSHOT_DIR"), QStringLiteral("OMARCHY_SCREENSHOT_DIR"),
                                QStringLiteral("OMARCHY_SCREENRECORD_DIR")})
      environment.insert(name, dir.path());
    environment.insert(QStringLiteral("XDG_CURRENT_DESKTOP"), QString());
    environment.insert(QStringLiteral("WAYLAND_DISPLAY"), QFileInfo(dir.path()).fileName());
    environment.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
    environment.insert(QStringLiteral("QT_QUICK_BACKEND"), QStringLiteral("software"));
    environment.insert(QStringLiteral("QT_QPA_PLATFORMTHEME"), QString());
    environment.insert(QStringLiteral("PATH"), dir.filePath("bin") + u':' + environment.value("PATH"));
    environment.insert(QStringLiteral("GIO_LOG"), log);

    QProcess process;
    process.setProcessEnvironment(environment);
    process.start(QCoreApplication::applicationDirPath() + QStringLiteral("/omaroll"), {pdf});
    QVERIFY(process.waitForFinished(20000));
    QCOMPARE(process.exitCode(), 0);
    QFile launched(log);
    QVERIFY(launched.open(QIODevice::ReadOnly));
    const QList<QByteArray> arguments = launched.readAll().split('\n');
    QCOMPARE(arguments.value(0), QByteArray("launch"));
    QCOMPARE(arguments.value(1), dir.filePath("applications/viewer.desktop").toUtf8());
    QCOMPARE(arguments.value(2), QFileInfo(pdf).canonicalFilePath().toUtf8());
    // And PDFs now open in the viewer without Omaroll in between.
    QFile list(dir.filePath("mimeapps.list"));
    QVERIFY(list.open(QIODevice::ReadOnly));
    const QByteArray lists = list.readAll();
    QVERIFY2(lists.contains("application/pdf=viewer.desktop"), lists.constData());
    QVERIFY2(!lists.contains("omaroll"), lists.constData());

    // gio could not start the viewer: Omaroll opens the PDF itself.
    environment.insert(QStringLiteral("GIO_EXIT"), QStringLiteral("1"));
    QProcess fallback;
    fallback.setProcessEnvironment(environment);
    fallback.start(QCoreApplication::applicationDirPath() + QStringLiteral("/omaroll"), {pdf});
    QVERIFY(fallback.waitForStarted());
    const auto stop = qScopeGuard([&] {
      fallback.terminate();
      if (!fallback.waitForFinished(3000)) {
        fallback.kill();
        fallback.waitForFinished();
      }
    });
    QVERIFY2(!fallback.waitForFinished(3000), fallback.readAllStandardError().constData());
  }

  void videoNameOnImageFileStaysAnImage() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(Qt::green);
    // A recording name on a PNG: the medium has to win, or the grid offers
    // "Trim" on something omacut cannot open.
    QVERIFY(
        image.save(dir.filePath(QStringLiteral("screenrecording-2026-08-31_10-00-00.png")), "PNG"));

    const auto records =
        CaptureScanner::scan({{dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video}});
    QCOMPARE(records.size(), 1);
    QCOMPARE(records.first().kind, CaptureRecord::Screenshot);
  }

  void pdfsAreScannedRenderedAndInspected() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("reference.pdf"));
    {
      QPdfWriter writer(path);
      writer.setResolution(96);
      QPainter painter(&writer);
      QVERIFY(painter.isActive());
      painter.drawText(QPoint(120, 160), QStringLiteral("Omaroll PDF page one"));
      QVERIFY(writer.newPage());
      painter.drawText(QPoint(120, 160), QStringLiteral("Omaroll PDF page two"));
      painter.end();
    }

    const auto records =
        CaptureScanner::scan({{dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video}});
    QCOMPARE(records.size(), 1);
    QCOMPARE(records.first().kind, CaptureRecord::Document);
    QVERIFY(records.first().isDocument());
    QVERIFY(!records.first().isVideo());

    if (!PdfSupport::available()) {
      QSKIP("Poppler is not installed");
    }
    const QImage preview = PdfSupport::renderPage(path, 2, QSize(420, 420));
    QVERIFY(!preview.isNull());
    QVERIFY(preview.width() > 0);
    QVERIFY(preview.height() > 0);

    PdfInspector inspector;
    QVERIFY(inspector.available());
    inspector.inspect(path);
    QTRY_VERIFY_WITH_TIMEOUT(!inspector.loading(), 5000);
    QCOMPARE(inspector.pageCount(), 2);
    QVERIFY(inspector.error().isEmpty());
  }

  void pdfAppReadsDesktopEntries() {
    const auto entry = PdfApp::readEntry(QStringLiteral(
        "# comment\n[Desktop Entry]\nName[de]=Dokumentbetrachter\nName=Document Viewer\n"
        "Type=Application\nExec=papers %U\n[Desktop Action new]\nName=New Window\n"));
    QCOMPARE(entry.name, QStringLiteral("Document Viewer"));
    QVERIFY(entry.offered);
    QVERIFY(!PdfApp::readEntry("[Desktop Entry]\nName=A\nType=Application\nNoDisplay=true\n").offered);
    QVERIFY(!PdfApp::readEntry("[Desktop Entry]\nName=A\nType=Application\nHidden=true\n").offered);
    QVERIFY(!PdfApp::readEntry("[Desktop Entry]\nName=A\nType=Link\n").offered);
    // Keys outside the main group say nothing about the app.
    QVERIFY(!PdfApp::readEntry("[Other]\nType=Application\nName=A\n").offered);
    QVERIFY(PdfApp::readEntry("[Other]\nName=B\n[Desktop Entry]\nType=Application\n").name.isEmpty());
  }

  void pdfAppListsHandlersOfOneSection() {
    const QString text = QStringLiteral(
        "[Added Associations]\napplication/pdf=added.desktop;\n"
        "[Default Applications]\nimage/png=imv.desktop\n"
        " application/pdf = org.gnome.Papers.desktop; okular.desktop;;org.gnome.Papers.desktop\n"
        "application/pdfx=other.desktop\n");
    QCOMPARE(PdfApp::handlersIn(text, QStringLiteral("Default Applications")),
             (QStringList{"org.gnome.Papers.desktop", "okular.desktop"}));
    QCOMPARE(PdfApp::handlersIn(text, QStringLiteral("Added Associations")),
             QStringList{"added.desktop"});
    QVERIFY(PdfApp::handlersIn(text, QStringLiteral("MIME Cache")).isEmpty());
  }

  void pdfAppPrefersTheUsersChoiceThenADocumentViewer() {
    const QString omaroll = QStringLiteral("io.github.tsouth89.omaroll.desktop");
    const QStringList installed{"brave-browser.desktop", "libreoffice-draw.desktop", omaroll,
                                "org.pwmt.zathura.desktop", "org.gnome.Papers.desktop"};
    // Omaroll never hands a PDF to itself, so its own default is passed over.
    QCOMPARE(PdfApp::candidates(omaroll, QString(), installed),
             (QStringList{"org.gnome.Papers.desktop", "org.pwmt.zathura.desktop",
                          "brave-browser.desktop", "libreoffice-draw.desktop"}));
    QCOMPARE(PdfApp::candidates("brave-browser.desktop", "org.gnome.Papers.desktop", installed).mid(0, 3),
             (QStringList{"brave-browser.desktop", "org.gnome.Papers.desktop", "org.pwmt.zathura.desktop"}));
    // Omarchy's default comes before the usual viewers.
    QCOMPARE(PdfApp::candidates(QString(), "org.pwmt.zathura.desktop", installed).first(),
             QStringLiteral("org.pwmt.zathura.desktop"));
    // Ids that are not plain desktop file names are never looked up.
    QVERIFY(PdfApp::candidates("../x.desktop", "papers", {}).isEmpty());
  }

  // A user upgrading from Omaroll as their PDF app gets the app it replaced
  // back, or the document viewer when nothing was recorded, and only once.
  void pdfDefaultIsGivenBackOnce() {
    if (QStandardPaths::findExecutable(QStringLiteral("xdg-mime")).isEmpty()) {
      QSKIP("xdg-mime is not installed");
    }
    QTemporaryDir dir;
    QList<QPair<const char*, QByteArray>> saved;
    for (const char* name : {"XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_DATA_DIRS", "XDG_CONFIG_DIRS",
                             "XDG_CURRENT_DESKTOP"}) {
      saved.append({name, qgetenv(name)});
    }
    const auto cleanup = qScopeGuard([&] {
      for (const auto& pair : saved)
        pair.second.isNull() ? qunsetenv(pair.first) : qputenv(pair.first, pair.second);
    });
    const auto write = [](const QString& path, const QByteArray& bytes) {
      QFile file(path);
      QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
      QCOMPARE(file.write(bytes), bytes.size());
    };
    const auto query = [] {
      QProcess process;
      process.start(QStringLiteral("xdg-mime"), {"query", "default", "application/pdf"});
      process.waitForFinished(5000);
      return QString::fromUtf8(process.readAllStandardOutput()).trimmed();
    };
    const auto setUp = [&](const QString& name) {
      const QString root = dir.filePath(name);
      qputenv("XDG_CONFIG_HOME", (root + "/config").toUtf8());
      qputenv("XDG_DATA_HOME", (root + "/data").toUtf8());
      qputenv("XDG_DATA_DIRS", (root + "/system").toUtf8());
      qputenv("XDG_CONFIG_DIRS", (root + "/system").toUtf8());
      qputenv("XDG_CURRENT_DESKTOP", "");
      QVERIFY(QDir().mkpath(root + "/config"));
      QVERIFY(QDir().mkpath(root + "/system"));
      const QString apps = root + "/data/applications/";
      QVERIFY(QDir().mkpath(apps));
      // xdg-mime passes over a default whose program is not installed, so
      // every entry here runs one that is, Omaroll's included.
      for (const auto& [id, title] : QList<QPair<QString, QByteArray>>{
               {"io.github.tsouth89.omaroll.desktop", "Omaroll"},
               {"org.gnome.Papers.desktop", "Document Viewer"}, {"brave-browser.desktop", "Brave"},
               {"evince.desktop", "Evince"}}) {
        // Omaroll's own entry no longer offers PDFs, as after an upgrade.
        write(apps + id, "[Desktop Entry]\nType=Application\nName=" + title + "\nExec=/usr/bin/true %U\n" +
                             (title == "Omaroll" ? QByteArray("MimeType=image/png;\n")
                                                 : QByteArray("MimeType=application/pdf;\n")));
      }
      // The cache lists a browser first, as Arch's does.
      write(apps + "mimeinfo.cache",
            "[MIME Cache]\napplication/pdf=brave-browser.desktop;evince.desktop;org.gnome.Papers.desktop;\n");
    };
    // The desktop file no longer offers PDFs, yet a line naming Omaroll still
    // makes it the default: that is what an upgrade leaves behind.
    const QByteArray omarollLine =
        "[Default Applications]\napplication/pdf=io.github.tsouth89.omaroll.desktop\n";

    // Nothing recorded: the document viewer, not the browser the cache names.
    setUp("unrecorded");
    write(dir.filePath("unrecorded/config/mimeapps.list"), omarollLine);
    QCOMPARE(query(), QStringLiteral("io.github.tsouth89.omaroll.desktop"));
    QVERIFY(MimeDefaults::releasePdf());
    QCOMPARE(query(), QStringLiteral("org.gnome.Papers.desktop"));
    const auto found = PdfApp::find();
    QVERIFY(found);
    QCOMPARE(found->name, QStringLiteral("Document Viewer"));
    // Once only: Omaroll chosen again afterwards is the user's own choice.
    write(dir.filePath("unrecorded/config/mimeapps.list"), omarollLine);
    QVERIFY(MimeDefaults::releasePdf());
    QCOMPARE(query(), QStringLiteral("io.github.tsouth89.omaroll.desktop"));
    // And still nothing reads PDFs in Omaroll: the next app answers.
    const auto next = PdfApp::find();
    QVERIFY(next);
    QCOMPARE(next->id, QStringLiteral("org.gnome.Papers.desktop"));

    // An older --set-default pdf recorded what it replaced: that comes back.
    setUp("recorded");
    write(dir.filePath("recorded/config/mimeapps.list"),
          "[Default Applications]\napplication/pdf=evince.desktop\n");
    MimeDefaults defaults;
    QVERIFY(defaults.apply(false, "pdf").contains("-> io.github.tsouth89.omaroll.desktop"));
    QCOMPARE(query(), QStringLiteral("io.github.tsouth89.omaroll.desktop"));
    QVERIFY(MimeDefaults::releasePdf());
    QCOMPARE(query(), QStringLiteral("evince.desktop"));

    // Omaroll ahead of another app on the line, with nothing recorded: the
    // other app was chosen too, and stays.
    setUp("shared");
    write(dir.filePath("shared/config/mimeapps.list"),
          "[Default Applications]\napplication/pdf=io.github.tsouth89.omaroll.desktop;evince.desktop;\n");
    QVERIFY(MimeDefaults::releasePdf());
    QCOMPARE(query(), QStringLiteral("evince.desktop"));

    // The hand-back's own note is not a type left to restore: setting and
    // restoring pictures afterwards still removes the list it made.
    setUp("structure");
    // Another app answers for pictures, or Omaroll would already be their default.
    write(dir.filePath("structure/data/applications/imv.desktop"),
          "[Desktop Entry]\nType=Application\nName=imv\nExec=/usr/bin/true %F\nMimeType=image/png;\n");
    write(dir.filePath("structure/data/applications/mimeinfo.cache"),
          "[MIME Cache]\napplication/pdf=brave-browser.desktop;\nimage/png=imv.desktop;\n");
    QVERIFY(MimeDefaults::releasePdf());
    const QString setImages = defaults.apply(false, "images");
    QVERIFY2(setImages.contains("-> io.github.tsouth89.omaroll.desktop"), qPrintable(setImages));
    QVERIFY(QFileInfo::exists(dir.filePath("structure/config/mimeapps.list")));
    defaults.apply(true, "images");
    QVERIFY(defaults.succeeded());
    QVERIFY(!QFileInfo::exists(dir.filePath("structure/config/mimeapps.list")));

    // An entry left by an uninstalled app is passed over, and a desktop id
    // with a hyphen can name a file in a folder below applications/.
    setUp("entries");
    write(dir.filePath("entries/data/applications/stale.desktop"),
          "[Desktop Entry]\nType=Application\nName=Gone\nExec=/nonexistent/reader %U\n"
          "MimeType=application/pdf;\n");
    write(dir.filePath("entries/config/mimeapps.list"),
          "[Default Applications]\napplication/pdf=stale.desktop\n");
    {
      const auto found = PdfApp::find();
      QVERIFY(found);
      QVERIFY(found->id != QStringLiteral("stale.desktop"));
    }
    QVERIFY(QDir().mkpath(dir.filePath("entries/data/applications/vendor")));
    write(dir.filePath("entries/data/applications/vendor/reader.desktop"),
          "[Desktop Entry]\nType=Application\nName=Vendor Reader\nExec=/usr/bin/true %U\n"
          "MimeType=application/pdf;\n");
    write(dir.filePath("entries/config/mimeapps.list"),
          "[Default Applications]\napplication/pdf=vendor-reader.desktop\n");
    if (query() == QStringLiteral("vendor-reader.desktop")) {
      const auto found = PdfApp::find();
      QVERIFY(found);
      QCOMPARE(found->id, QStringLiteral("vendor-reader.desktop"));
      QCOMPARE(found->path, dir.filePath("entries/data/applications/vendor/reader.desktop"));
    } else {
      qInfo("xdg-mime does not resolve desktop ids in folders here");
    }

    // Someone who never made Omaroll their PDF app keeps their choice.
    setUp("untouched");
    const QByteArray mine = "[Default Applications]\napplication/pdf=brave-browser.desktop\n";
    write(dir.filePath("untouched/config/mimeapps.list"), mine);
    QVERIFY(MimeDefaults::releasePdf());
    QFile list(dir.filePath("untouched/config/mimeapps.list"));
    QVERIFY(list.open(QIODevice::ReadOnly));
    QCOMPARE(list.readAll(), mine);
  }

  // --- Filtering and sorting -------------------------------------------

  void namesSortNaturally_data() {
    QTest::addColumn<QString>("localeName");
    QTest::newRow("minimal-environment") << QStringLiteral("C");
    QTest::newRow("english") << QStringLiteral("en_US");
    QTest::newRow("german") << QStringLiteral("de_DE");
  }

  void namesSortNaturally() {
    QFETCH(QString, localeName);
    const QLocale previousLocale;
    const auto restoreLocale = qScopeGuard([&] { QLocale::setDefault(previousLocale); });
    QLocale::setDefault(QLocale(localeName));
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    for (const char* variable : {"OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR", "OMARCHY_SCREENRECORD_DIR",
                                 "XDG_PICTURES_DIR", "XDG_VIDEOS_DIR", "XDG_DOWNLOAD_DIR"}) {
      QVERIFY(qputenv(variable, dir.path().toUtf8()));
    }
    const QStringList names = {QStringLiteral("photo10.png"), QStringLiteral("photo2.png"),
                              QStringLiteral("Photo02.png"), QStringLiteral("photo1.png"),
                              QStringLiteral("旅行10.png"), QStringLiteral("旅行2.png")};
    QImage image(8, 8, QImage::Format_RGB32);
    image.fill(Qt::gray);
    for (const QString& name : names) {
      QVERIFY(image.save(dir.filePath(name)));
    }
    QVERIFY(QDir().mkpath(dir.filePath(QStringLiteral("other"))));
    QVERIFY(image.save(dir.filePath(QStringLiteral("other/photo2.png"))));
    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    CaptureFilterModel proxy;
    proxy.setSourceModel(&model);
    proxy.setSortMode(CaptureFilterModel::NameAscending);
    QTRY_COMPARE_WITH_TIMEOUT(proxy.count(), 7, 5000);
    const auto row = [&](const QString& name) { return proxy.rowOf(dir.filePath(name)); };
    QVERIFY(row(QStringLiteral("photo1.png")) < row(QStringLiteral("photo2.png")));
    QVERIFY(row(QStringLiteral("photo2.png")) < row(QStringLiteral("photo10.png")));
    QVERIFY(row(QStringLiteral("Photo02.png")) < row(QStringLiteral("photo10.png")));
    QVERIFY(row(QStringLiteral("旅行2.png")) < row(QStringLiteral("旅行10.png")));
    QVERIFY(row(QStringLiteral("other/photo2.png")) < row(QStringLiteral("photo2.png")));
    QStringList firstOrder;
    for (int i = 0; i < proxy.count(); ++i) {
      firstOrder.append(proxy.pathAt(i));
    }
    proxy.setSortMode(CaptureFilterModel::NewestFirst);
    proxy.setSortMode(CaptureFilterModel::NameAscending);
    for (int i = 0; i < proxy.count(); ++i) {
      QCOMPARE(proxy.pathAt(i), firstOrder.at(i));
    }
  }

  void filterModelSortsAndFilters() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(qputenv("OMASNAP_SCREENSHOT_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENSHOT_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENRECORD_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("XDG_PICTURES_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("XDG_VIDEOS_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("XDG_DOWNLOAD_DIR", dir.path().toUtf8()));

    // mtime is set explicitly. A file with a producer name takes its timestamp
    // from the name, but an unnamed one falls back to mtime, and a file written
    // during the test would otherwise always be the newest thing in the
    // library.
    const auto write = [&](const QString& name, int edge, const QDateTime& stamp) {
      QImage image(edge, edge, QImage::Format_RGB32);
      image.fill(Qt::gray);
      const QString path = dir.filePath(name);
      QDir().mkpath(QFileInfo(path).absolutePath());
      QVERIFY(image.save(path, "PNG"));
      QFile file(path);
      QVERIFY(file.open(QIODevice::ReadWrite));
      QVERIFY(file.setFileTime(stamp, QFileDevice::FileModificationTime));
      file.close();
    };

    write(QStringLiteral("screenshot-2026-08-30_10-00-00.png"), 8,
          QDateTime(QDate(2026, 8, 30), QTime(10, 0)));
    write(QStringLiteral("screenshot-2026-08-31_10-00-00.png"), 64,
          QDateTime(QDate(2026, 8, 31), QTime(10, 0)));
    write(QStringLiteral("beach.png"), 16, QDateTime(QDate(2026, 8, 20), QTime(9, 0)));

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);

    QSignalSpy spy(&model, &CaptureModel::countChanged);
    QVERIFY(spy.wait(5000));

    CaptureFilterModel proxy;
    proxy.setSourceModel(&model);
    QCOMPARE(proxy.count(), 3);

    // Newest first by default.
    proxy.setSortMode(CaptureFilterModel::NewestFirst);
    QCOMPARE(proxy.fileNameAt(0), QStringLiteral("screenshot-2026-08-31_10-00-00.png"));

    proxy.setSortMode(CaptureFilterModel::OldestFirst);
    QCOMPARE(proxy.fileNameAt(0), QStringLiteral("beach.png"));

    // Size sorting reads the file, not the name.
    proxy.setSortMode(CaptureFilterModel::LargestFirst);
    QCOMPARE(proxy.fileNameAt(0), QStringLiteral("screenshot-2026-08-31_10-00-00.png"));

    proxy.setSortMode(CaptureFilterModel::NameAscending);
    QCOMPARE(proxy.fileNameAt(0), QStringLiteral("beach.png"));

    // Only the two named screenshots are Screenshots; beach.png falls back.
    proxy.setSortMode(CaptureFilterModel::NewestFirst);
    proxy.setKindFilter(CaptureRecord::Screenshot);
    QCOMPARE(proxy.count(), 2);

    proxy.setKindFilter(CaptureFilterModel::kAllKinds);
    proxy.setSearchText(QStringLiteral("beach"));
    QCOMPARE(proxy.count(), 1);
    QCOMPARE(proxy.fileNameAt(0), QStringLiteral("beach.png"));

    // The header's total must update even when a new source row is excluded
    // by the active filter and the proxy's visible count stays unchanged.
    QSignalSpy sourceCountChanged(&proxy, &CaptureFilterModel::countChanged);
    QSignalSpy rescanned(&model, &CaptureModel::countChanged);
    write(QStringLiteral("mountain.png"), 12, QDateTime(QDate(2026, 8, 19), QTime(9, 0)));
    model.refresh();
    QVERIFY(rescanned.wait(5000));
    QCOMPARE(proxy.sourceCount(), 4);
    QCOMPARE(proxy.count(), 1);
    QVERIFY(!sourceCountChanged.isEmpty());
    QTRY_COMPARE(proxy.folderItemCount(dir.path()), 4);

    proxy.setSearchText({});
    QCOMPARE(proxy.count(), 4);

    const QString beachPath = dir.filePath(QStringLiteral("beach.png"));
    proxy.setOcrText(beachPath, QStringLiteral("Invoice overdue total"));
    proxy.setSearchText(QStringLiteral("beach overdue"));
    QCOMPARE(proxy.count(), 1);
    QCOMPARE(proxy.pathAt(0), beachPath);
    proxy.setSearchText({});

    // A caption is searched like the filename and the picture text.
    settings.setCaption(beachPath, QStringLiteral("Sunset from the pier"));
    QTRY_COMPARE_WITH_TIMEOUT(model.recordAt(model.rowOf(beachPath)).caption,
                              QStringLiteral("Sunset from the pier"), 1000);
    proxy.setSearchText(QStringLiteral("pier"));
    QCOMPARE(proxy.count(), 1);
    QCOMPARE(proxy.pathAt(0), beachPath);
    settings.setCaption(beachPath, QString());
    QTRY_COMPARE_WITH_TIMEOUT(proxy.count(), 0, 1000);
    proxy.setSearchText({});

    rescanned.clear();
    write(QStringLiteral("album/forest.png"), 18, QDateTime(QDate(2026, 8, 18), QTime(9, 0)));
    model.refresh();
    QVERIFY(rescanned.wait(5000));
    QCOMPARE(proxy.count(), 5);
    QTRY_COMPARE(proxy.folders(), QStringList({dir.path(), dir.filePath(QStringLiteral("album"))}));
    QCOMPARE(proxy.folderItemCount(dir.path()), 5);
    QCOMPARE(proxy.folderItemCount(dir.filePath(QStringLiteral("album"))), 1);
    QCOMPARE(proxy.folderItemCount(dir.filePath(QStringLiteral("missing"))), 0);
    proxy.setFolderFilter(dir.path());
    QCOMPARE(proxy.count(), 5);
    proxy.setFolderFilter(dir.filePath(QStringLiteral("album")));
    QCOMPARE(proxy.count(), 1);
    proxy.setFolderFilter(dir.filePath(QStringLiteral("another-folder")));
    QCOMPARE(proxy.count(), 0);
    proxy.setFolderFilter({});
    QCOMPARE(proxy.count(), 5);
    const QString beach = dir.filePath(QStringLiteral("beach.png"));
    proxy.setAlbumFilter(QStringLiteral("Weekend"),
                         {beach, dir.filePath(QStringLiteral("album/forest.png"))});
    QCOMPARE(proxy.count(), 2);
    QCOMPARE(proxy.adjacentPath(beach, 1), dir.filePath(QStringLiteral("album/forest.png")));
    QCOMPARE(proxy.adjacentPath(beach, -1), dir.filePath(QStringLiteral("album/forest.png")));
    proxy.setAlbumFilter({}, {});
    QCOMPARE(proxy.count(), 5);

    proxy.setDateRange(QStringLiteral("2026-08-30"), QStringLiteral("2026-08-31"));
    QCOMPARE(proxy.count(), 2);
    QCOMPARE(proxy.dateFrom(), QStringLiteral("2026-08-30"));
    QCOMPARE(proxy.dateTo(), QStringLiteral("2026-08-31"));
    proxy.clearDateRange();
    QCOMPARE(proxy.count(), 5);
    proxy.setModifiedAfter(QStringLiteral("2026-08-20T09:00:00"));
    QCOMPARE(proxy.count(), 2);
    QVERIFY(!proxy.modifiedAfter().isEmpty());
    proxy.clearDateRange();
    QCOMPARE(proxy.count(), 5);
    QTRY_VERIFY_WITH_TIMEOUT(!proxy.dateBuckets().isEmpty(), 1000);
    QCOMPARE(proxy.dateDays(QStringLiteral("2026-08")).size(), 5);

    // Camera and lens filters come from the metadata index. The choice lists
    // count the library, not the current view, and the filter survives a
    // saved view round trip.
    QVERIFY(proxy.cameras().isEmpty());
    const CaptureRecord& beachRecord = model.recordAt(model.rowOf(beach));
    model.applyMetadata({{beach, beachRecord.modified, beachRecord.bytes, {}, beachRecord.device,
                          beachRecord.inode, QStringLiteral("Sony ILCE-7M3"),
                          QStringLiteral("FE 24-70mm F2.8 GM")}});
    QTRY_COMPARE_WITH_TIMEOUT(proxy.cameras().size(), 1, 1000);
    QCOMPARE(proxy.cameras().first().toMap().value(QStringLiteral("name")).toString(),
             QStringLiteral("Sony ILCE-7M3"));
    QCOMPARE(proxy.cameras().first().toMap().value(QStringLiteral("count")).toInt(), 1);
    QCOMPARE(proxy.lenses().size(), 1);
    proxy.setCameraFilter(QStringLiteral("Sony ILCE-7M3"));
    QCOMPARE(proxy.count(), 1);
    QCOMPARE(proxy.pathAt(0), beach);
    proxy.setLensFilter(QStringLiteral("Some other lens"));
    QCOMPARE(proxy.count(), 0);
    proxy.setLensFilter(QStringLiteral("FE 24-70mm F2.8 GM"));
    QCOMPARE(proxy.count(), 1);
    const QVariantMap cameraView = proxy.currentView();
    QCOMPARE(cameraView.value(QStringLiteral("camera")).toString(), QStringLiteral("Sony ILCE-7M3"));
    proxy.setCameraFilter({});
    proxy.setLensFilter({});
    QCOMPARE(proxy.count(), 5);
    proxy.applyView(QStringLiteral("Sony shots"), cameraView);
    QCOMPARE(proxy.cameraFilter(), QStringLiteral("Sony ILCE-7M3"));
    QCOMPARE(proxy.count(), 1);
    proxy.clearSmartCollection();
    proxy.setCameraFilter({});
    proxy.setLensFilter({});

    // Ratings come from the settings marks, filter by a minimum and sort
    // highest first; a saved view keeps the minimum.
    settings.setRating({beach}, 4);
    QTRY_COMPARE_WITH_TIMEOUT(model.recordAt(model.rowOf(beach)).rating, 4, 1000);
    proxy.setMinimumRating(3);
    QCOMPARE(proxy.count(), 1);
    QCOMPARE(proxy.pathAt(0), beach);
    proxy.setMinimumRating(5);
    QCOMPARE(proxy.count(), 0);
    const QVariantMap ratedView = proxy.currentView();
    QCOMPARE(ratedView.value(QStringLiteral("minRating")).toInt(), 5);
    proxy.setMinimumRating(0);
    QCOMPARE(proxy.count(), 5);
    proxy.setSortMode(CaptureFilterModel::RatingFirst);
    QCOMPARE(proxy.pathAt(0), beach);
    proxy.setSortMode(CaptureFilterModel::NewestFirst);
    proxy.applyView(QStringLiteral("Five stars"), ratedView);
    QCOMPARE(proxy.minimumRating(), 5);
    QCOMPARE(proxy.count(), 0);
    proxy.clearSmartCollection();
    proxy.setMinimumRating(0);
    settings.setRating({beach}, 0);
    QTRY_COMPARE_WITH_TIMEOUT(model.recordAt(model.rowOf(beach)).rating, 0, 1000);
    QCOMPARE(proxy.count(), 5);

    const QString forest = dir.filePath(QStringLiteral("album/forest.png"));
    proxy.setTagFilter(QStringLiteral("Review"), {beach, forest});
    QCOMPARE(proxy.count(), 2);
    const QVariantMap savedView = proxy.currentView();
    proxy.applyView(QStringLiteral("Review pictures"), savedView, {beach, forest});
    QCOMPARE(proxy.smartCollectionFilter(), QStringLiteral("Review pictures"));
    QCOMPARE(proxy.count(), 2);
    proxy.setSearchText(QStringLiteral("beach"));
    QVERIFY(proxy.smartCollectionFilter().isEmpty());
    QCOMPARE(proxy.count(), 1);
    proxy.setSearchText({});
    proxy.setTagFilter({}, {});
    QCOMPARE(proxy.count(), 5);

    // Navigation must visit every visible row once before wrapping, in both
    // directions. A one-step assertion misses cycles that accidentally cover
    // only part of a mixed library.
    const QString first = proxy.pathAt(0);
    for (const int direction : {1, -1}) {
      QSet<QString> visited;
      QString path = first;
      for (int step = 0; step < proxy.count(); ++step) {
        QVERIFY(!path.isEmpty());
        QVERIFY(!visited.contains(path));
        visited.insert(path);
        path = proxy.adjacentPath(path, direction);
      }
      QCOMPARE(visited.size(), proxy.count());
      QCOMPARE(path, first);
    }

    const QString next = proxy.adjacentPathInFolder(beach, 1);
    const QString previous = proxy.adjacentPathInFolder(beach, -1);
    QVERIFY(!next.isEmpty());
    QVERIFY(!previous.isEmpty());
    QCOMPARE(QFileInfo(next).absolutePath(), dir.path());
    QCOMPARE(QFileInfo(previous).absolutePath(), dir.path());
    for (const int direction : {1, -1}) {
      QSet<QString> visited;
      QString path = beach;
      do {
        QVERIFY(!visited.contains(path));
        visited.insert(path);
        path = proxy.adjacentPathInFolder(path, direction);
      } while (path != beach);
      QCOMPARE(visited.size(), 4);
    }
    QCOMPARE(proxy.adjacentPathInFolder(QStringLiteral("/missing.png"), 1), QString());
  }

  void localOcrSearchRunsOnceThenUsesItsPrivateCache() {
    QTemporaryDir dir;
    QTemporaryDir cacheDir;
    QVERIFY(dir.isValid());

    const QByteArray previousCache = qgetenv("XDG_CACHE_HOME");
    const QByteArray previousPath = qgetenv("PATH");
    const QByteArray previousLanguages = qgetenv("OMARCHY_OCR_LANGS");
    const QByteArray previousLog = qgetenv("OMAROLL_OCR_TEST_LOG");
    const QByteArray previousPictures = qgetenv("XDG_PICTURES_DIR");
    const QByteArray previousVideos = qgetenv("XDG_VIDEOS_DIR");
    const QByteArray previousShots = qgetenv("OMARCHY_SCREENSHOT_DIR");
    const QByteArray previousRecordings = qgetenv("OMARCHY_SCREENRECORD_DIR");
    const auto restore = qScopeGuard([&] {
      const auto putBack = [](const char* name, const QByteArray& value) {
        value.isNull() ? qunsetenv(name) : qputenv(name, value);
      };
      putBack("XDG_CACHE_HOME", previousCache);
      putBack("PATH", previousPath);
      putBack("OMARCHY_OCR_LANGS", previousLanguages);
      putBack("OMAROLL_OCR_TEST_LOG", previousLog);
      putBack("XDG_PICTURES_DIR", previousPictures);
      putBack("XDG_VIDEOS_DIR", previousVideos);
      qunsetenv("OMASNAP_SCREENSHOT_DIR");
      putBack("OMARCHY_SCREENSHOT_DIR", previousShots);
      putBack("OMARCHY_SCREENRECORD_DIR", previousRecordings);
    });

    qputenv("XDG_CACHE_HOME", cacheDir.path().toUtf8());
    const QString logPath = dir.filePath(QStringLiteral("ocr-runs.log"));
    QFile tesseract(dir.filePath(QStringLiteral("tesseract")));
    QVERIFY(tesseract.open(QIODevice::WriteOnly));
    tesseract.write("#!/bin/sh\n"
                    "printf 'Invoice total forty two\\n'\n"
                    "printf 'run\\n' >> \"$OMAROLL_OCR_TEST_LOG\"\n");
    tesseract.close();
    QVERIFY(tesseract.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                     QFileDevice::ExeOwner));
    QVERIFY(qputenv("PATH", dir.path().toUtf8()));
    QVERIFY(qputenv("OMAROLL_OCR_TEST_LOG", logPath.toUtf8()));
    for (const char* name : {"XDG_PICTURES_DIR", "XDG_VIDEOS_DIR", "OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR",
                             "OMARCHY_SCREENRECORD_DIR"}) {
      QVERIFY(qputenv(name, dir.path().toUtf8()));
    }

    { QFile log(logPath); QVERIFY(log.open(QIODevice::WriteOnly)); }
    const QString imagePath = dir.filePath(QStringLiteral("capture-001.png"));
    QImage image(16, 12, QImage::Format_RGB32);
    image.fill(Qt::white);
    QVERIFY(image.save(imagePath, "PNG"));

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QSignalSpy scanned(&model, &CaptureModel::countChanged);
    QVERIFY(scanned.wait(5000));
    QCOMPARE(model.rowCount(), 1);

    QVERIFY(QDir().mkpath(OcrIndex::cacheDirectory()));
    const QString legacyPath = OcrIndex::cacheDirectory() + QLatin1Char('/') +
        QString::fromLatin1(QCryptographicHash::hash(imagePath.toUtf8(), QCryptographicHash::Sha256).toHex())
        + QStringLiteral(".ocr");
    {
      QFile legacy(legacyPath);
      QVERIFY(legacy.open(QIODevice::WriteOnly));
      QDataStream stream(&legacy);
      stream.setVersion(QDataStream::Qt_6_0);
      stream << quint32(0x4f435231) << quint16(3) << imagePath
             << model.recordAt(0).modified << model.recordAt(0).bytes
             << QStringLiteral("Invoice total forty two");
    }

    const auto runSearch = [&] {
      CaptureFilterModel proxy;
      proxy.setSourceModel(&model);
      OcrIndex index(&model);
      QVERIFY(index.available());
      connect(&index, &OcrIndex::textReady, &proxy, &CaptureFilterModel::setOcrText);
      proxy.setSearchText(QStringLiteral("invoice forty"));
      index.setSearchText(proxy.searchText());
      QTRY_COMPARE_WITH_TIMEOUT(proxy.count(), 1, 3000);
      QCOMPARE(proxy.pathAt(0), imagePath);
      QCOMPARE(proxy.ocrSnippetAt(0), QStringLiteral("Invoice total forty two"));
      QTRY_VERIFY_WITH_TIMEOUT(!index.indexing(), 3000);
      QCOMPARE(index.completed(), 1);
      QCOMPARE(index.total(), 1);
      proxy.setSearchText(QStringLiteral("capture"));
      QTRY_COMPARE_WITH_TIMEOUT(proxy.count(), 1, 1000);
      QVERIFY(proxy.ocrSnippetAt(0).isEmpty());
    };

    qputenv("OMARCHY_OCR_LANGS", "deu+eng");
    runSearch();
    QVERIFY(!QFile::exists(legacyPath));
    qputenv("OMARCHY_OCR_LANGS", " deu + eng ");
    runSearch();
    qputenv("OMARCHY_OCR_LANGS", "eng");
    runSearch();
    runSearch();
    qputenv("OMARCHY_OCR_LANGS", "deu+eng");
    runSearch();
    {
      OcrIndex index(&model);
      QThreadPool::globalInstance()->waitForDone();
      QCOMPARE(index.clearCache(), 2);
    }

    image = QImage(20, 14, QImage::Format_RGB32);
    image.fill(Qt::black);
    QVERIFY(image.save(imagePath, "PNG"));
    QFile changed(imagePath);
    QVERIFY(changed.open(QIODevice::ReadWrite));
    QVERIFY(changed.setFileTime(QDateTime::currentDateTime().addSecs(2),
                                QFileDevice::FileModificationTime));
    changed.close();
    scanned.clear();
    model.refresh();
    QVERIFY(scanned.wait(5000));
    runSearch();

    QFile log(logPath);
    QVERIFY(log.open(QIODevice::ReadOnly));
    QCOMPARE(log.readAll(), QByteArray("run\nrun\n"));
    const QDir cache(OcrIndex::cacheDirectory());
    QCOMPARE(cache.entryList({QStringLiteral("*.ocr")}, QDir::Files).size(), 1);
    const QFileInfo entry(
        cache.filePath(cache.entryList({QStringLiteral("*.ocr")}, QDir::Files).first()));
    QVERIFY(!(entry.permissions() & (QFileDevice::ReadGroup | QFileDevice::ReadOther)));

    CaptureFilterModel proxy;
    proxy.setSourceModel(&model);
    OcrIndex index(&model);
    connect(&index, &OcrIndex::textReady, &proxy, &CaptureFilterModel::setOcrText);
    proxy.setSearchText(QStringLiteral("invoice forty"));
    index.setSearchText(proxy.searchText());
    QTRY_COMPARE_WITH_TIMEOUT(proxy.count(), 1, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(!index.indexing(), 3000);
    QCOMPARE(index.completed(), 1);
    QCOMPARE(index.total(), 1);
    QCOMPARE(index.clearCache(), 1);
    QTRY_COMPARE_WITH_TIMEOUT(proxy.count(), 0, 1000);
    QCOMPARE(cache.entryList({QStringLiteral("*.ocr")}, QDir::Files).size(), 0);
  }

  void sparseOcrRetryImprovesWeakRecognitionAndCachesTheResult() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QByteArray previousPath = qgetenv("PATH");
    const QByteArray previousLog = qgetenv("OMAROLL_OCR_SPARSE_LOG");
    const QByteArray previousCache = qgetenv("XDG_CACHE_HOME");
    const QByteArray previousPictures = qgetenv("XDG_PICTURES_DIR");
    const QByteArray previousVideos = qgetenv("XDG_VIDEOS_DIR");
    const QByteArray previousShots = qgetenv("OMARCHY_SCREENSHOT_DIR");
    const QByteArray previousRecordings = qgetenv("OMARCHY_SCREENRECORD_DIR");
    const auto restore = qScopeGuard([&] {
      const auto putBack = [](const char* name, const QByteArray& value) {
        value.isNull() ? qunsetenv(name) : qputenv(name, value);
      };
      putBack("PATH", previousPath);
      putBack("OMAROLL_OCR_SPARSE_LOG", previousLog);
      putBack("XDG_CACHE_HOME", previousCache);
      putBack("XDG_PICTURES_DIR", previousPictures);
      putBack("XDG_VIDEOS_DIR", previousVideos);
      qunsetenv("OMASNAP_SCREENSHOT_DIR");
      putBack("OMARCHY_SCREENSHOT_DIR", previousShots);
      putBack("OMARCHY_SCREENRECORD_DIR", previousRecordings);
    });

    const QString logPath = dir.filePath(QStringLiteral("sparse-runs.log"));
    QFile tesseract(dir.filePath(QStringLiteral("tesseract")));
    QVERIFY(tesseract.open(QIODevice::WriteOnly));
    tesseract.write("#!/bin/sh\n"
                    "printf '%s\\n' \"$*\" >> \"$OMAROLL_OCR_SPARSE_LOG\"\n"
                    "sparse_mode=false\n"
                    "for argument do\n"
                    "  [ \"$argument\" = 11 ] && sparse_mode=true\n"
                    "done\n"
                    "case \"$1\" in\n"
                    "  *sparse*)\n"
                    "    if $sparse_mode; then printf 'Isolated label found\\n'; "
                    "else printf 'x\\n'; fi ;;\n"
                    "  *background*) printf 'x\\n' ;;\n"
                    "  *) printf 'Enough text from the normal pass\\n' ;;\n"
                    "esac\n");
    tesseract.close();
    QVERIFY(tesseract.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                     QFileDevice::ExeOwner));
    QVERIFY(qputenv("PATH", dir.path().toUtf8() + ':' + previousPath));
    QVERIFY(qputenv("OMAROLL_OCR_SPARSE_LOG", logPath.toUtf8()));
    QVERIFY(qputenv("XDG_CACHE_HOME", dir.filePath(QStringLiteral("cache")).toUtf8()));
    for (const char* name : {"XDG_PICTURES_DIR", "XDG_VIDEOS_DIR", "OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR",
                             "OMARCHY_SCREENRECORD_DIR"}) {
      QVERIFY(qputenv(name, dir.path().toUtf8()));
    }

    const auto makeImage = [&dir](const QString& name) {
      const QString path = dir.filePath(name);
      QImage image(16, 12, QImage::Format_RGB32);
      image.fill(Qt::white);
      return image.save(path, "PNG") ? path : QString();
    };
    const QString sparse = makeImage(QStringLiteral("sparse.png"));
    const QString normal = makeImage(QStringLiteral("normal.png"));
    const QString background = makeImage(QStringLiteral("background.png"));
    QVERIFY(!sparse.isEmpty() && !normal.isEmpty() && !background.isEmpty());

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QSignalSpy scanned(&model, &CaptureModel::countChanged);
    QVERIFY(scanned.wait(5000));
    QCOMPARE(model.rowCount(), 3);

    CaptureFilterModel proxy;
    proxy.setSourceModel(&model);
    OcrIndex index(&model);
    QVERIFY(index.available());
    connect(&index, &OcrIndex::textReady, &proxy, &CaptureFilterModel::setOcrText);

    index.recognize(sparse);
    QTRY_VERIFY_WITH_TIMEOUT(!index.reviewing(), 3000);
    QCOMPARE(index.reviewText(), QStringLiteral("Isolated label found"));
    proxy.setSearchText(QStringLiteral("isolated label"));
    QCOMPARE(proxy.count(), 1);
    QCOMPARE(proxy.pathAt(0), sparse);
    proxy.setSearchText({});

    index.cancelReview();
    index.recognize(sparse);
    QVERIFY(!index.reviewing());
    QCOMPARE(index.reviewText(), QStringLiteral("Isolated label found"));

    index.recognize(normal);
    QTRY_VERIFY_WITH_TIMEOUT(!index.reviewing(), 3000);
    QCOMPARE(index.reviewText(), QStringLiteral("Enough text from the normal pass"));

    // Background search remains single-pass even when its result is weak.
    index.cancelReview();
    proxy.setSearchText(QStringLiteral("not present"));
    index.setSearchText(proxy.searchText());
    QTRY_VERIFY_WITH_TIMEOUT(!index.indexing(), 3000);
    QCOMPARE(proxy.count(), 0);

    QFile log(logPath);
    QVERIFY(log.open(QIODevice::ReadOnly));
    const QStringList runs =
        QString::fromUtf8(log.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QCOMPARE(runs.size(), 4);
    QVERIFY(!runs.at(0).contains(QStringLiteral("--psm 11")));
    QVERIFY(runs.at(1).contains(QStringLiteral("--psm 11")));
    QVERIFY(!runs.at(2).contains(QStringLiteral("--psm 11")));
    QVERIFY(!runs.at(3).contains(QStringLiteral("--psm 11")));
  }

  void clearingOcrSearchStopsTheQueuedLibraryWork() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QByteArray previousPath = qgetenv("PATH");
    const QByteArray previousLog = qgetenv("OMAROLL_OCR_CANCEL_LOG");
    const QByteArray previousCache = qgetenv("XDG_CACHE_HOME");
    const QByteArray previousPictures = qgetenv("XDG_PICTURES_DIR");
    const QByteArray previousVideos = qgetenv("XDG_VIDEOS_DIR");
    const QByteArray previousShots = qgetenv("OMARCHY_SCREENSHOT_DIR");
    const QByteArray previousRecordings = qgetenv("OMARCHY_SCREENRECORD_DIR");
    const auto restore = qScopeGuard([&] {
      const auto putBack = [](const char* name, const QByteArray& value) {
        value.isNull() ? qunsetenv(name) : qputenv(name, value);
      };
      putBack("PATH", previousPath);
      putBack("OMAROLL_OCR_CANCEL_LOG", previousLog);
      putBack("XDG_CACHE_HOME", previousCache);
      putBack("XDG_PICTURES_DIR", previousPictures);
      putBack("XDG_VIDEOS_DIR", previousVideos);
      qunsetenv("OMASNAP_SCREENSHOT_DIR");
      putBack("OMARCHY_SCREENSHOT_DIR", previousShots);
      putBack("OMARCHY_SCREENRECORD_DIR", previousRecordings);
    });

    const QString logPath = dir.filePath(QStringLiteral("ocr-cancel.log"));
    QFile tesseract(dir.filePath(QStringLiteral("tesseract")));
    QVERIFY(tesseract.open(QIODevice::WriteOnly));
    tesseract.write("#!/bin/sh\n"
                    "printf 'run\\n' >> \"$OMAROLL_OCR_CANCEL_LOG\"\n"
                    "/usr/bin/sleep 0.15\n"
                    "printf 'Nothing relevant here\\n'\n");
    tesseract.close();
    QVERIFY(tesseract.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                     QFileDevice::ExeOwner));
    QVERIFY(qputenv("PATH", dir.path().toUtf8()));
    QVERIFY(qputenv("OMAROLL_OCR_CANCEL_LOG", logPath.toUtf8()));
    QVERIFY(qputenv("XDG_CACHE_HOME", dir.filePath(QStringLiteral("cache")).toUtf8()));
    for (const char* name : {"XDG_PICTURES_DIR", "XDG_VIDEOS_DIR", "OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR",
                             "OMARCHY_SCREENRECORD_DIR"}) {
      QVERIFY(qputenv(name, dir.path().toUtf8()));
    }

    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(Qt::white);
    for (int index = 0; index < 16; ++index) {
      QVERIFY(image.save(dir.filePath(QStringLiteral("photo-%1.png").arg(index)), "PNG"));
    }

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QSignalSpy scanned(&model, &CaptureModel::countChanged);
    QVERIFY(scanned.wait(5000));
    QCOMPARE(model.rowCount(), 16);

    OcrIndex index(&model);
    index.setSearchText(QStringLiteral("needle"));
    QTRY_VERIFY(index.indexing());
    QCOMPARE(index.total(), 16);
    index.setSearchText({});
    QVERIFY(!index.indexing());
    QCOMPARE(index.total(), 0);

    QTest::qWait(300);
    QFile log(logPath);
    QVERIFY(log.open(QIODevice::ReadOnly));
    QCOMPARE(log.readAll().count("run\n"), 1);
  }

  void ocrReviewPreservesLayoutHandlesEmptyAndRejectsStaleResults() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QByteArray previousPath = qgetenv("PATH");
    const QByteArray previousLog = qgetenv("OMAROLL_OCR_REVIEW_LOG");
    const QByteArray previousPictures = qgetenv("XDG_PICTURES_DIR");
    const QByteArray previousVideos = qgetenv("XDG_VIDEOS_DIR");
    const QByteArray previousShots = qgetenv("OMARCHY_SCREENSHOT_DIR");
    const QByteArray previousRecordings = qgetenv("OMARCHY_SCREENRECORD_DIR");
    const auto restore = qScopeGuard([&] {
      const auto putBack = [](const char* name, const QByteArray& value) {
        value.isNull() ? qunsetenv(name) : qputenv(name, value);
      };
      putBack("PATH", previousPath);
      putBack("OMAROLL_OCR_REVIEW_LOG", previousLog);
      putBack("XDG_PICTURES_DIR", previousPictures);
      putBack("XDG_VIDEOS_DIR", previousVideos);
      qunsetenv("OMASNAP_SCREENSHOT_DIR");
      putBack("OMARCHY_SCREENSHOT_DIR", previousShots);
      putBack("OMARCHY_SCREENRECORD_DIR", previousRecordings);
    });

    const QString logPath = dir.filePath(QStringLiteral("review-runs.log"));
    QFile tesseract(dir.filePath(QStringLiteral("tesseract")));
    QVERIFY(tesseract.open(QIODevice::WriteOnly));
    tesseract.write("#!/bin/sh\n"
                    "printf 'run\\n' >> \"$OMAROLL_OCR_REVIEW_LOG\"\n"
                    "case \"$1\" in\n"
                    "  *slow*) /usr/bin/sleep 0.2; printf 'STALE\\n' ;;\n"
                    "  *empty*) ;;\n"
                    "  *fail*) exit 2 ;;\n"
                    "  *) printf 'Alpha  beta\\nSecond line\\n' ;;\n"
                    "esac\n");
    tesseract.close();
    QVERIFY(tesseract.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                     QFileDevice::ExeOwner));
    QVERIFY(qputenv("PATH", dir.path().toUtf8() + ':' + previousPath));
    QVERIFY(qputenv("OMAROLL_OCR_REVIEW_LOG", logPath.toUtf8()));
    for (const char* name : {"XDG_PICTURES_DIR", "XDG_VIDEOS_DIR", "OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR",
                             "OMARCHY_SCREENRECORD_DIR"}) {
      QVERIFY(qputenv(name, dir.path().toUtf8()));
    }

    const auto makeImage = [&dir](const QString& name) {
      const QString path = dir.filePath(name);
      QImage image(16, 12, QImage::Format_RGB32);
      image.fill(Qt::white);
      return image.save(path, "PNG") ? path : QString();
    };
    const QString layout = makeImage(QStringLiteral("layout.png"));
    const QString empty = makeImage(QStringLiteral("empty.png"));
    const QString failure = makeImage(QStringLiteral("fail.png"));
    const QString slow = makeImage(QStringLiteral("slow.png"));
    const QString fresh = makeImage(QStringLiteral("fresh.png"));
    QVERIFY(!layout.isEmpty() && !empty.isEmpty() && !failure.isEmpty() && !slow.isEmpty() &&
            !fresh.isEmpty());

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QSignalSpy scanned(&model, &CaptureModel::countChanged);
    QVERIFY(scanned.wait(5000));
    QCOMPARE(model.rowCount(), 5);

    OcrIndex index(&model);
    QVERIFY(index.available());
    index.recognize(layout);
    QTRY_VERIFY_WITH_TIMEOUT(!index.reviewing(), 3000);
    QCOMPARE(index.reviewPath(), layout);
    QCOMPARE(index.reviewText(), QStringLiteral("Alpha  beta\nSecond line"));
    QVERIFY(index.reviewError().isEmpty());

    // The second review comes from the shared private cache without another
    // process, and the layout text remains distinct from normalized search.
    index.cancelReview();
    index.recognize(layout);
    QVERIFY(!index.reviewing());
    QCOMPARE(index.reviewText(), QStringLiteral("Alpha  beta\nSecond line"));

    index.recognize(empty);
    QTRY_VERIFY_WITH_TIMEOUT(!index.reviewing(), 3000);
    QVERIFY(index.reviewText().isEmpty());
    QVERIFY(index.reviewError().isEmpty());

    index.recognize(failure);
    QTRY_VERIFY_WITH_TIMEOUT(!index.reviewing(), 3000);
    QVERIFY(index.reviewText().isEmpty());
    QCOMPARE(index.reviewError(), QStringLiteral("Could not extract text"));

    // A result from the previous image must not overwrite a newer request.
    index.recognize(slow);
    index.recognize(fresh);
    QTRY_VERIFY_WITH_TIMEOUT(!index.reviewing(), 3000);
    QCOMPARE(index.reviewPath(), fresh);
    QCOMPARE(index.reviewText(), QStringLiteral("Alpha  beta\nSecond line"));
    QVERIFY(index.reviewError().isEmpty());

    QFile log(logPath);
    QVERIFY(log.open(QIODevice::ReadOnly));
    const qsizetype runs = log.readAll().count("run\n");
    // The replaced slow review may be killed before its helper reaches the
    // first instruction, or immediately after it. Either way only the fresh
    // result is published.
    QVERIFY(runs == 5 || runs == 6);
    log.close();

    // An explicit review jumps ahead of an in-flight background search. The
    // interrupted search item is then retried, rather than being recorded as
    // a failure or silently dropped.
    const auto runCount = [&] {
      QFile runsFile(logPath);
      return runsFile.open(QIODevice::ReadOnly) ? runsFile.readAll().count("run\n") : qsizetype(-1);
    };
    index.cancelReview();
    index.setSearchText(QStringLiteral("needle"));
    QTRY_VERIFY(index.indexing());
    QTRY_VERIFY(runCount() > runs);
    const qsizetype beforePriorityReview = runCount();
    index.recognize(layout, true);
    QTRY_VERIFY_WITH_TIMEOUT(!index.reviewing(), 1000);
    QCOMPARE(index.reviewText(), QStringLiteral("Alpha  beta\nSecond line"));
    QTRY_VERIFY_WITH_TIMEOUT(!index.indexing(), 3000);
    QCOMPARE(runCount(), beforePriorityReview + 2);
    index.setSearchText({});
  }

  void qrDetectionCachesOnlyPresenceAndRejectsStaleResults() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QByteArray previousPath = qgetenv("PATH");
    const QByteArray previousLog = qgetenv("OMAROLL_QR_TEST_LOG");
    const QByteArray previousPictures = qgetenv("XDG_PICTURES_DIR");
    const QByteArray previousVideos = qgetenv("XDG_VIDEOS_DIR");
    const QByteArray previousShots = qgetenv("OMARCHY_SCREENSHOT_DIR");
    const QByteArray previousRecordings = qgetenv("OMARCHY_SCREENRECORD_DIR");
    const auto restore = qScopeGuard([&] {
      const auto putBack = [](const char* name, const QByteArray& value) {
        value.isNull() ? qunsetenv(name) : qputenv(name, value);
      };
      putBack("PATH", previousPath);
      putBack("OMAROLL_QR_TEST_LOG", previousLog);
      putBack("XDG_PICTURES_DIR", previousPictures);
      putBack("XDG_VIDEOS_DIR", previousVideos);
      qunsetenv("OMASNAP_SCREENSHOT_DIR");
      putBack("OMARCHY_SCREENSHOT_DIR", previousShots);
      putBack("OMARCHY_SCREENRECORD_DIR", previousRecordings);
    });

    const QString logPath = dir.filePath(QStringLiteral("qr-runs.log"));
    QFile zbar(dir.filePath(QStringLiteral("zbarimg")));
    QVERIFY(zbar.open(QIODevice::WriteOnly));
    zbar.write("#!/bin/sh\n"
               "printf 'run\\n' >> \"$OMAROLL_QR_TEST_LOG\"\n"
               "for last do :; done\n"
               "case \"$last\" in\n"
               "  *slow*) /usr/bin/sleep 0.2; printf 'old-secret\\n' ;;\n"
               "  *positive*) printf 'otpauth://private-value\\n' ;;\n"
               "  *) exit 4 ;;\n"
               "esac\n");
    zbar.close();
    QVERIFY(zbar.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                QFileDevice::ExeOwner));
    QVERIFY(qputenv("PATH", dir.path().toUtf8() + ':' + previousPath));
    QVERIFY(qputenv("OMAROLL_QR_TEST_LOG", logPath.toUtf8()));
    for (const char* name : {"XDG_PICTURES_DIR", "XDG_VIDEOS_DIR", "OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR",
                             "OMARCHY_SCREENRECORD_DIR"}) {
      QVERIFY(qputenv(name, dir.path().toUtf8()));
    }

    const auto makeImage = [&dir](const QString& name) {
      const QString path = dir.filePath(name);
      QImage image(16, 12, QImage::Format_RGB32);
      image.fill(Qt::white);
      return image.save(path, "PNG") ? path : QString();
    };
    const QString positive = makeImage(QStringLiteral("positive.png"));
    const QString negative = makeImage(QStringLiteral("negative.png"));
    const QString slow = makeImage(QStringLiteral("slow.png"));
    const QString fresh = makeImage(QStringLiteral("fresh-positive.png"));
    QVERIFY(!positive.isEmpty() && !negative.isEmpty() && !slow.isEmpty() && !fresh.isEmpty());

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QSignalSpy scanned(&model, &CaptureModel::countChanged);
    QVERIFY(scanned.wait(5000));
    QCOMPARE(model.rowCount(), 4);

    QrDetector detector(&model);
    QVERIFY(detector.available());
    detector.inspect(positive);
    QTRY_VERIFY_WITH_TIMEOUT(!detector.checking(), 3000);
    QCOMPARE(detector.path(), positive);
    QVERIFY(detector.detected());

    // A second inspection uses the in-memory identity cache. The decoded
    // value is intentionally not exposed by the detector at all.
    detector.inspect(positive);
    QVERIFY(!detector.checking());
    QVERIFY(detector.detected());
    {
      QFile log(logPath);
      QVERIFY(log.open(QIODevice::ReadOnly));
      QCOMPARE(log.readAll().count("run\n"), 1);
    }

    detector.inspect(negative);
    QTRY_VERIFY_WITH_TIMEOUT(!detector.checking(), 3000);
    QVERIFY(!detector.detected());

    detector.inspect(slow);
    detector.inspect(fresh);
    QTRY_VERIFY_WITH_TIMEOUT(!detector.checking(), 3000);
    QCOMPARE(detector.path(), fresh);
    QVERIFY(detector.detected());

    // Cancelling the slow check must not cache a false negative for it.
    detector.inspect(slow);
    QTRY_VERIFY_WITH_TIMEOUT(!detector.checking(), 3000);
    QCOMPARE(detector.path(), slow);
    QVERIFY(detector.detected());

    QFile log(logPath);
    QVERIFY(log.open(QIODevice::ReadOnly));
    const qsizetype runs = log.readAll().count("run\n");
    QVERIFY(runs == 4 || runs == 5);
    detector.clear();
    QVERIFY(detector.path().isEmpty());
    QVERIFY(!detector.checking());
    QVERIFY(!detector.detected());
  }

  void qrDetectionStopsSafelyDuringTeardown_data() {
    QTest::addColumn<int>("destructionOrder");
    QTest::newRow("parent-deletes-model-first") << 0;
    QTest::newRow("detector-dies-before-model") << 1;
    QTest::newRow("model-dies-with-detector-alive") << 2;
  }

  void qrDetectionStopsSafelyDuringTeardown() {
    QFETCH(int, destructionOrder);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    QMap<QByteArray, QByteArray> previousEnvironment;
    for (const char* name : {"PATH", "OMAROLL_QR_TEST_FIFO", "OMAROLL_QR_TEST_PID",
                             "XDG_PICTURES_DIR", "XDG_VIDEOS_DIR", "OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR",
                             "OMARCHY_SCREENRECORD_DIR"}) {
      previousEnvironment.insert(name, qgetenv(name));
    }
    const auto restore = qScopeGuard([&] {
      for (auto it = previousEnvironment.cbegin(); it != previousEnvironment.cend(); ++it) {
        it.value().isNull() ? qunsetenv(it.key().constData())
                            : qputenv(it.key().constData(), it.value());
      }
    });

    const QString fifoPath = dir.filePath(QStringLiteral("helper-gate"));
    const QString pidPath = dir.filePath(QStringLiteral("helper.pid"));
    QCOMPARE(::mkfifo(QFile::encodeName(fifoPath).constData(), 0600), 0);
    // Holding both ends open lets the helper open its reader and guarantees
    // that read cannot finish with EOF before the destruction under test.
    const int gate = ::open(QFile::encodeName(fifoPath).constData(), O_RDWR | O_NONBLOCK);
    QVERIFY(gate >= 0);
    const auto closeGate = qScopeGuard([&] { ::close(gate); });

    QFile zbar(dir.filePath(QStringLiteral("zbarimg")));
    QVERIFY(zbar.open(QIODevice::WriteOnly));
    zbar.write("#!/bin/sh\n"
               "exec 3< \"$OMAROLL_QR_TEST_FIFO\"\n"
               "printf '%s\\n' \"$$\" > \"$OMAROLL_QR_TEST_PID\"\n"
               "IFS= read -r reply <&3\n"
               "printf 'private-value\\n'\n");
    zbar.close();
    QVERIFY(zbar.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                QFileDevice::ExeOwner));
    QVERIFY(qputenv("PATH", dir.path().toUtf8() + ':' + previousEnvironment.value("PATH")));
    QVERIFY(qputenv("OMAROLL_QR_TEST_FIFO", fifoPath.toUtf8()));
    QVERIFY(qputenv("OMAROLL_QR_TEST_PID", pidPath.toUtf8()));
    for (const char* name : {"XDG_PICTURES_DIR", "XDG_VIDEOS_DIR", "OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR",
                             "OMARCHY_SCREENRECORD_DIR"}) {
      QVERIFY(qputenv(name, dir.path().toUtf8()));
    }

    const QString imagePath = dir.filePath(QStringLiteral("capture.png"));
    QImage image(16, 12, QImage::Format_RGB32);
    image.fill(Qt::white);
    QVERIFY(image.save(imagePath, "PNG"));
    AppSettings settings;
    settings.setScanDownloads(false);
    auto owner = std::make_unique<QObject>();
    auto* model = new CaptureModel(&settings, owner.get());
    QSignalSpy scanned(model, &CaptureModel::countChanged);
    QVERIFY(scanned.wait(5000));
    QCOMPARE(model->rowCount(), 1);
    auto* detector = new QrDetector(model, owner.get());
    detector->inspect(imagePath);
    QVERIFY(detector->checking());
    const auto helperPid = [&] {
      QFile file(pidPath);
      return file.open(QIODevice::ReadOnly) ? file.readAll().trimmed().toLongLong() : qint64(0);
    };
    QTRY_VERIFY_WITH_TIMEOUT(helperPid() > 0, 3000);
    const pid_t pid = static_cast<pid_t>(helperPid());
    QCOMPARE(::kill(pid, 0), 0);
    QVERIFY(detector->checking());

    if (destructionOrder == 0) {
      // Match QObject child teardown: the model was registered first, so it
      // is deleted before the detector kills and synchronously reaps zbar.
      owner.reset();
    } else if (destructionOrder == 1) {
      QSignalSpy stateChanged(detector, &QrDetector::stateChanged);
      delete detector;
      QCOMPARE(stateChanged.size(), 0);
      QCOMPARE(model->rowCount(), 1);
    } else {
      delete model;
      QVERIFY(!detector->checking());
      QVERIFY(!detector->detected());
      QVERIFY(detector->path().isEmpty());
      // Deliver the helper's late finished callback while the detector lives.
      QTRY_VERIFY_WITH_TIMEOUT(::kill(pid, 0) == -1 && errno == ESRCH, 3000);
      QSignalSpy stateChanged(detector, &QrDetector::stateChanged);
      detector->inspect(imagePath);
      QVERIFY(!detector->checking());
      QVERIFY(!detector->detected());
      QCOMPARE(stateChanged.size(), 1);
      owner.reset();
    }
    // A killed but unreaped helper still has a PID; require full cleanup.
    QCOMPARE(::kill(pid, 0), -1);
    QCOMPARE(errno, ESRCH);
  }

  void equalSortKeysHaveStableOrder() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(qputenv("OMASNAP_SCREENSHOT_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENSHOT_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENRECORD_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("XDG_PICTURES_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("XDG_VIDEOS_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("XDG_DOWNLOAD_DIR", dir.path().toUtf8()));

    const QDateTime stamp(QDate(2026, 8, 20), QTime(9, 0));
    const auto write = [&](const QString& relativePath) {
      const QString path = dir.filePath(relativePath);
      QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
      QImage image(16, 16, QImage::Format_RGB32);
      image.fill(Qt::gray);
      QVERIFY(image.save(path, "PNG"));
      QFile file(path);
      QVERIFY(file.open(QIODevice::ReadWrite));
      QVERIFY(file.setFileTime(stamp, QFileDevice::FileModificationTime));
    };

    // Reverse path order on disk so deterministic results cannot come from
    // insertion order. All three otherwise have the same sort keys.
    write(QStringLiteral("z/duplicate.png"));
    write(QStringLiteral("m/duplicate.png"));
    write(QStringLiteral("a/duplicate.png"));

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QSignalSpy scanned(&model, &CaptureModel::countChanged);
    QVERIFY(scanned.wait(5000));

    CaptureFilterModel proxy;
    proxy.setSourceModel(&model);
    QCOMPARE(proxy.count(), 3);
    const QStringList expected = {
        dir.filePath(QStringLiteral("a/duplicate.png")),
        dir.filePath(QStringLiteral("m/duplicate.png")),
        dir.filePath(QStringLiteral("z/duplicate.png")),
    };
    for (const int mode : {CaptureFilterModel::NewestFirst, CaptureFilterModel::OldestFirst,
                           CaptureFilterModel::LargestFirst, CaptureFilterModel::SmallestFirst,
                           CaptureFilterModel::NameAscending}) {
      proxy.setSortMode(mode);
      QStringList actual;
      for (int row = 0; row < proxy.count(); ++row) {
        actual.append(proxy.pathAt(row));
      }
      QCOMPARE(actual, expected);
    }
  }

  void exactDuplicateReviewHashesOnlyPlausibleMatchesAndUpdates() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(qputenv("OMASNAP_SCREENSHOT_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENSHOT_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENRECORD_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("XDG_PICTURES_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("XDG_VIDEOS_DIR", dir.path().toUtf8()));

    const QByteArray same(2 * 1024 * 1024, 'a');
    const QByteArray sameSizeDifferent(2 * 1024 * 1024, 'b');
    const auto write = [&](const QString& name, const QByteArray& content) {
      QFile file(dir.filePath(name));
      QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
      QCOMPARE(file.write(content), content.size());
    };
    write(QStringLiteral("first.png"), same);
    write(QStringLiteral("copy.png"), same);
    write(QStringLiteral("same-size-but-different.png"), sameSizeDifferent);
    write(QStringLiteral("unique.png"), QByteArray("one of a kind"));

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QSignalSpy scanned(&model, &CaptureModel::countChanged);
    QVERIFY(scanned.wait(5000));
    QCOMPARE(model.rowCount(), 4);

    CaptureFilterModel proxy;
    proxy.setSourceModel(&model);
    DuplicateIndex duplicates(&model);
    connect(&duplicates, &DuplicateIndex::groupsChanged, &proxy,
            [&] { proxy.setDuplicateGroups(duplicates.groups()); });
    proxy.setDuplicatesOnly(true);
    duplicates.setActive(true);

    QTRY_COMPARE_WITH_TIMEOUT(duplicates.groupCount(), 1, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!duplicates.scanning(), 5000);
    QCOMPARE(duplicates.total(), 3);
    QCOMPARE(duplicates.completed(), 3);
    QCOMPARE(duplicates.duplicateCount(), 2);
    QCOMPARE(proxy.count(), 2);
    const QString firstPath = dir.filePath(QStringLiteral("first.png"));
    const QString copyPath = dir.filePath(QStringLiteral("copy.png"));
    QCOMPARE(duplicates.groupPaths(firstPath), QStringList({copyPath, firstPath}));
    QCOMPARE(duplicates.otherCopies(firstPath), QStringList {copyPath});
    QCOMPARE(proxy.gridLabelAt(0), QStringLiteral("Exact match 1 of 1"));
    QCOMPARE(proxy.gridLabelAt(1), QStringLiteral("Exact match 1 of 1"));
    QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("first.png"))));
    QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("copy.png"))));

    // Dirty groups cannot nominate destructive cleanup targets.
    duplicates.refresh();
    QVERIFY(!duplicates.ready());
    QVERIFY(duplicates.otherCopies(firstPath).isEmpty());
    QTRY_VERIFY_WITH_TIMEOUT(!duplicates.otherCopies(firstPath).isEmpty(), 5000);
    // Reopening an unchanged review reuses the in-memory hashes immediately.
    duplicates.setActive(false);
    duplicates.setActive(true);
    QVERIFY(!duplicates.scanning());
    QCOMPARE(proxy.count(), 2);

    // Rewriting one copy invalidates its identity. The live library change
    // triggers a new comparison and both former matches leave the view.
    write(QStringLiteral("copy.png"), QByteArray("no longer the same"));
    model.refresh();
    QTRY_COMPARE_WITH_TIMEOUT(duplicates.groupCount(), 0, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(proxy.count(), 0, 5000);
    QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("first.png"))));
    QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("copy.png"))));
  }

  // Date sorts section the grid by the calendar day of the captured moment,
  // which is what the sort uses, or by month where days are thin; rows are
  // laid out per section and only changed rows are reported.
  // Rows are matched by section and place, so a capture added to or taken
  // from one day is a row inserted or removed in that day, and a new day is
  // a header and row inserted where it sorts. Geometry is exact.
  void sectionRowsChangeLocallyAndGiveExactOffsets() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    for (const char* name : {"OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR", "OMARCHY_SCREENRECORD_DIR",
                             "XDG_PICTURES_DIR", "XDG_VIDEOS_DIR"}) {
      QVERIFY(qputenv(name, dir.path().toUtf8()));
    }
    QImage tiny(8, 8, QImage::Format_RGB32);
    tiny.fill(Qt::darkMagenta);
    const auto shot = [&](const QDate& date, int hour) {
      const QString path = dir.filePath(
          QStringLiteral("screenshot-%1_%2-00-00.png")
              .arg(date.toString(Qt::ISODate))
              .arg(hour, 2, 10, QLatin1Char('0')));
      return tiny.save(path) ? path : QString();
    };
    const QDate may4(2019, 5, 4);
    const QDate may3(2019, 5, 3);
    const QDate may2(2019, 5, 2);
    for (int hour : {12, 11, 10}) QVERIFY(!shot(may4, hour).isEmpty());
    for (int hour : {12, 11}) QVERIFY(!shot(may3, hour).isEmpty());
    for (int hour : {12, 11}) QVERIFY(!shot(may2, hour).isEmpty());

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QSignalSpy scanned(&model, &CaptureModel::countChanged);
    QVERIFY(scanned.wait(5000));
    QCOMPARE(model.rowCount(), 7);
    CaptureFilterModel proxy;
    proxy.setSourceModel(&model);
    auto* rows = qobject_cast<SectionRows*>(proxy.sectionRows());
    QVERIFY(rows);
    QAbstractItemModelTester tester(rows, QAbstractItemModelTester::FailureReportingMode::QtTest);
    rows->setColumns(2);
    rows->setActive(true);
    rows->rebuildNow();
    // [4 May] 0-1 2 [3 May] 3-4 [2 May] 5-6
    const auto shape = [&] {
      QStringList result;
      for (int row = 0; row < rows->rowCount(); ++row) {
        const QVariantMap at = rows->rowAt(row);
        result.append(at.value(QStringLiteral("header")).toBool()
                          ? QStringLiteral("H")
                          : QStringLiteral("%1+%2").arg(at.value(QStringLiteral("first")).toInt())
                                .arg(at.value(QStringLiteral("count")).toInt()));
      }
      return result.join(QLatin1Char(' '));
    };
    QCOMPARE(shape(), QStringLiteral("H 0+2 2+1 H 3+2 H 5+2"));

    // Exact offsets: headers 40 high, tile rows 100.
    QCOMPARE(rows->rowY(0, 40, 100), 0.0);
    QCOMPARE(rows->rowY(1, 40, 100), 40.0);
    QCOMPARE(rows->rowY(3, 40, 100), 240.0);
    QCOMPARE(rows->rowY(4, 40, 100), 280.0);
    QCOMPARE(rows->totalHeight(40, 100), 3 * 40.0 + 4 * 100.0);
    QCOMPARE(rows->rowAtY(0, 40, 100), 0);
    QCOMPARE(rows->rowAtY(39.5, 40, 100), 0);
    QCOMPARE(rows->rowAtY(40, 40, 100), 1);
    QCOMPARE(rows->rowAtY(239, 40, 100), 2);
    QCOMPARE(rows->rowAtY(240, 40, 100), 3);
    QCOMPARE(rows->rowAtY(10000, 40, 100), 6);
    for (int row = 0; row < rows->rowCount(); ++row) {
      QCOMPARE(rows->rowAtY(rows->rowY(row, 40, 100) + 1, 40, 100), row);
    }
    QCOMPARE(rows->sectionFirstOf(0), 0);
    QCOMPARE(rows->sectionFirstOf(2), 0);
    QCOMPARE(rows->sectionFirstOf(4), 3);
    QCOMPARE(rows->sectionFirstOf(6), 5);
    QCOMPARE(rows->sectionFirstOf(7), -1);

    QSignalSpy inserted(rows, &QAbstractItemModel::rowsInserted);
    QSignalSpy removed(rows, &QAbstractItemModel::rowsRemoved);
    QSignalSpy reset(rows, &QAbstractItemModel::modelReset);
    const auto clearSpies = [&] {
      inserted.clear();
      removed.clear();
    };
    const auto range = [](const QSignalSpy& spy, int at) {
      return std::pair{spy.at(at).at(1).toInt(), spy.at(at).at(2).toInt()};
    };
    const auto add = [&](const QDate& date, int hour) {
      const QString path = shot(date, hour);
      model.refresh();
      const bool shown = QTest::qWaitFor([&] { return proxy.rowOf(path) >= 0; }, 5000);
      rows->rebuildNow();
      return shown ? path : QString();
    };
    const auto drop = [&](const QString& path) {
      QVERIFY(QFile::remove(path));
      model.refresh();
      QTRY_VERIFY_WITH_TIMEOUT(proxy.rowOf(path) < 0, 5000);
      rows->rebuildNow();
    };

    // A fourth capture on 4 May fills its last row: nothing is inserted or
    // removed anywhere.
    clearSpies();
    const QString fourth = add(may4, 13);
    QVERIFY(!fourth.isEmpty());
    QCOMPARE(shape(), QStringLiteral("H 0+2 2+2 H 4+2 H 6+2"));
    QVERIFY(inserted.isEmpty() && removed.isEmpty());
    // A fifth adds one row at the end of 4 May, above the other days.
    clearSpies();
    const QString fifth = add(may4, 14);
    QVERIFY(!fifth.isEmpty());
    QCOMPARE(shape(), QStringLiteral("H 0+2 2+2 4+1 H 5+2 H 7+2"));
    QCOMPARE(inserted.size(), 1);
    QCOMPARE(range(inserted, 0), std::pair(3, 3));
    QVERIFY(removed.isEmpty());
    // Taking it away again removes that row and nothing else.
    clearSpies();
    drop(fifth);
    QCOMPARE(shape(), QStringLiteral("H 0+2 2+2 H 4+2 H 6+2"));
    QCOMPARE(removed.size(), 1);
    QCOMPARE(range(removed, 0), std::pair(3, 3));
    QVERIFY(inserted.isEmpty());

    // A new newest day is a header and a row at the top.
    clearSpies();
    const QString may5 = add(QDate(2019, 5, 5), 9);
    QVERIFY(!may5.isEmpty());
    QCOMPARE(shape(), QStringLiteral("H 0+1 H 1+2 3+2 H 5+2 H 7+2"));
    QCOMPARE(inserted.size(), 1);
    QCOMPARE(range(inserted, 0), std::pair(0, 1));
    QVERIFY(removed.isEmpty());
    // An older day goes in after the last section's boundary.
    clearSpies();
    const QString older = add(QDate(2019, 5, 1), 9);
    QVERIFY(!older.isEmpty());
    QCOMPARE(shape(), QStringLiteral("H 0+1 H 1+2 3+2 H 5+2 H 7+2 H 9+1"));
    QCOMPARE(inserted.size(), 1);
    QCOMPARE(range(inserted, 0), std::pair(9, 10));
    clearSpies();
    drop(may5);
    QCOMPARE(shape(), QStringLiteral("H 0+2 2+2 H 4+2 H 6+2 H 8+1"));
    QCOMPARE(removed.size(), 1);
    QCOMPARE(range(removed, 0), std::pair(0, 1));
    QVERIFY(inserted.isEmpty());
    // The only capture of a day taken away removes its header and row.
    clearSpies();
    drop(older);
    QCOMPARE(shape(), QStringLiteral("H 0+2 2+2 H 4+2 H 6+2"));
    QCOMPARE(range(removed, 0), std::pair(7, 8));
    drop(fourth);
    QCOMPARE(shape(), QStringLiteral("H 0+2 2+1 H 3+2 H 5+2"));
    QVERIFY(reset.isEmpty());
  }

  void lateCaptureDatesKeepTheDateSortTrue() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    for (const char* name : {"OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR", "OMARCHY_SCREENRECORD_DIR",
                             "XDG_PICTURES_DIR", "XDG_VIDEOS_DIR"}) {
      QVERIFY(qputenv(name, dir.path().toUtf8()));
    }
    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QTRY_VERIFY(!model.scanning());

    // Files copied off a card today: each sorts by its copy time until its
    // camera date is read. The first two are exact copies made last, at the
    // top; the camera dates of every third file below arrive in the same
    // batch, as they do from the cache at launch.
    const QDateTime now = QDateTime::currentDateTime();
    QList<CaptureRecord> records;
    for (int row = 0; row < 60; ++row) {
      CaptureRecord record;
      record.path = dir.filePath(QStringLiteral("photo-%1.jpg").arg(row, 2, 10, QLatin1Char('0')));
      record.fileName = QFileInfo(record.path).fileName();
      record.kind = CaptureRecord::Picture;
      record.captured = now.addSecs(-60 * row);
      record.modified = record.captured.toMSecsSinceEpoch();
      record.bytes = 1000 + row;
      record.device = 1;
      record.inode = 100 + row;
      records.append(record);
    }
    model.setRecordsForTesting(records);
    CaptureFilterModel proxy;
    proxy.setSourceModel(&model);
    QAbstractItemModelTester tester(&proxy, QAbstractItemModelTester::FailureReportingMode::QtTest);
    proxy.setSortMode(CaptureFilterModel::NewestFirst);
    QCOMPARE(proxy.rowCount(), 60);

    QList<CaptureModel::MetadataUpdate> updates;
    QHash<QString, QDateTime> taken;
    const auto date = [&](int row, const QDateTime& when) {
      const CaptureRecord& record = records.at(row);
      updates.append({record.path, record.modified, record.bytes, when, record.device,
                      record.inode, QStringLiteral("Canon EOS R6"), {}});
      taken.insert(record.path, when);
    };
    date(0, QDateTime(QDate(2025, 10, 9), QTime(12, 0)));
    date(1, QDateTime(QDate(2025, 10, 1), QTime(9, 0)));
    for (int row = 10; row < 60; row += 3) {
      date(row, QDateTime(QDate(2025, 10, 1 + row % 28), QTime(8 + row % 10, 0)));
    }
    model.applyMetadata(updates);

    const auto sorted = [&](CaptureFilterModel::SortMode mode) {
      for (int row = 0; row < proxy.rowCount(); ++row) {
        const QDateTime here = proxy.data(proxy.index(row, 0), CaptureRoles::CapturedRole).toDateTime();
        const QString path = proxy.pathAt(row);
        if (taken.contains(path) && here != taken.value(path)) return false;
        if (row == 0) continue;
        const QDateTime above =
            proxy.data(proxy.index(row - 1, 0), CaptureRoles::CapturedRole).toDateTime();
        if (mode == CaptureFilterModel::NewestFirst ? above < here : above > here) {
          qWarning() << "out of order at" << row << above << here;
          return false;
        }
      }
      return true;
    };
    // The order the tiles and sections show, with no re-sort by hand.
    QVERIFY(sorted(CaptureFilterModel::NewestFirst));
    QCOMPARE(proxy.rowOf(records.at(2).path), 0);
    // The same holds in the other direction, and when the dates go back.
    proxy.setSortMode(CaptureFilterModel::OldestFirst);
    QVERIFY(sorted(CaptureFilterModel::OldestFirst));
    updates.clear();
    taken.clear();
    for (int row = 0; row < 60; row += 2) date(row, records.at(row).captured.addDays(-400));
    model.applyMetadata(updates);
    QVERIFY(sorted(CaptureFilterModel::OldestFirst));
    proxy.setSortMode(CaptureFilterModel::NewestFirst);
    QVERIFY(sorted(CaptureFilterModel::NewestFirst));
  }

  void dateSectionsFollowTheSortedDaysAndMonths() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    for (const char* name : {"OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR", "OMARCHY_SCREENRECORD_DIR",
                             "XDG_PICTURES_DIR", "XDG_VIDEOS_DIR"}) {
      QVERIFY(qputenv(name, dir.path().toUtf8()));
    }
    QImage tiny(8, 8, QImage::Format_RGB32);
    tiny.fill(Qt::darkCyan);
    const QDate today = QDate::currentDate();
    const QDate yesterday = today.addDays(-1);
    const auto shot = [&](const QDate& date, int hour) {
      const QString path = dir.filePath(
          QStringLiteral("screenshot-%1_%2-00-00.png")
              .arg(date.toString(Qt::ISODate))
              .arg(hour, 2, 10, QLatin1Char('0')));
      return tiny.save(path) ? path : QString();
    };
    // This month: four today and two yesterday. September 2025: three on
    // the 14th, one on the 2nd. August 2025: one on each of two days.
    for (int hour : {9, 10, 11, 12}) QVERIFY(!shot(today, hour).isEmpty());
    for (int hour : {8, 9}) QVERIFY(!shot(yesterday, hour).isEmpty());
    for (int hour : {8, 9, 10}) QVERIFY(!shot(QDate(2025, 9, 14), hour).isEmpty());
    QVERIFY(!shot(QDate(2025, 9, 2), 12).isEmpty());
    QVERIFY(!shot(QDate(2025, 8, 3), 12).isEmpty());
    QVERIFY(!shot(QDate(2025, 8, 17), 12).isEmpty());

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QSignalSpy scanned(&model, &CaptureModel::countChanged);
    QVERIFY(scanned.wait(5000));
    QCOMPARE(model.rowCount(), 12);
    CaptureFilterModel proxy;
    proxy.setSourceModel(&model);
    auto* rows = qobject_cast<SectionRows*>(proxy.sectionRows());
    QVERIFY(rows);
    QAbstractItemModelTester tester(rows, QAbstractItemModelTester::FailureReportingMode::QtTest);
    QCOMPARE(rows->mode(), int(SectionRows::DateSections));
    rows->setColumns(4);
    rows->setActive(true);
    rows->rebuildNow();

    const QLocale locale = QLocale::system();
    // The day label's own wording: this year's days by weekday.
    const auto day = [&](const QDate& date) {
      return locale.toString(date, date.year() == today.year() ? QStringLiteral("dddd, d MMMM")
                                                               : QStringLiteral("d MMMM yyyy"));
    };
    const auto labels = [&] {
      QStringList result;
      for (const SectionRows::Section& section : rows->computeSections()) {
        result.append(QStringLiteral("%1:%2:%3").arg(section.label).arg(section.first).arg(section.count));
      }
      return result;
    };
    // Days hold at least half a row on average this month and in September;
    // August's two single days collapse into one month section.
    const QString thisMonth = today.month() == yesterday.month() ? QString() : QStringLiteral("split");
    if (thisMonth.isEmpty()) {
      QCOMPARE(labels(), QStringList({QStringLiteral("Today:0:4"), QStringLiteral("Yesterday:4:2"),
                                      day(QDate(2025, 9, 14)) + QStringLiteral(":6:3"),
                                      day(QDate(2025, 9, 2)) + QStringLiteral(":9:1"),
                                      locale.toString(QDate(2025, 8, 1), QStringLiteral("MMMM yyyy")) +
                                          QStringLiteral(":10:2")}));
      // A header row, then the section's tiles in rows of four.
      QCOMPARE(rows->rowCount(), 10);
      QCOMPARE(rows->rowOfItem(0), 1);
      QCOMPARE(rows->rowOfItem(3), 1);
      QCOMPARE(rows->rowOfItem(4), 3);
      QCOMPARE(rows->rowOfItem(11), 9);
      QCOMPARE(rows->rowOfItem(12), -1);
      QCOMPARE(rows->sectionOfItem(5).value(QStringLiteral("first")).toInt(), 4);
      QCOMPARE(rows->sectionOfItem(5).value(QStringLiteral("headerRow")).toInt(), 2);
      QCOMPARE(rows->data(rows->index(2), SectionRows::DetailRole).toString(), QStringLiteral("2 items"));
      QCOMPARE(rows->data(rows->index(6), SectionRows::DetailRole).toString(), QStringLiteral("1 item"));
      QVERIFY(rows->data(rows->index(8), SectionRows::MonthRole).toBool());
    }

    // The date pill's months: day sections of one month merge, each with
    // its first header row; the scrubber reads a row's month.
    {
      const QVariantList months = rows->months();
      const QString thisKey = today.toString(QStringLiteral("yyyy-MM"));
      QStringList keys;
      for (const QVariant& value : months) keys.append(value.toMap().value(QStringLiteral("key")).toString());
      QCOMPARE(keys.first(), thisKey);
      QCOMPARE(keys.mid(keys.size() - 2), QStringList({QStringLiteral("2025-09"), QStringLiteral("2025-08")}));
      const QVariantMap september = months.at(keys.indexOf(QStringLiteral("2025-09"))).toMap();
      QCOMPARE(september.value(QStringLiteral("count")).toInt(), 4);
      QCOMPARE(september.value(QStringLiteral("year")).toInt(), 2025);
      QCOMPARE(september.value(QStringLiteral("label")).toString(),
               locale.toString(QDate(2025, 9, 1), QStringLiteral("MMMM yyyy")));
      const int header = september.value(QStringLiteral("headerRow")).toInt();
      QCOMPARE(rows->headerRowOfMonth(QStringLiteral("2025-09")), header);
      QVERIFY(rows->rowAt(header).value(QStringLiteral("header")).toBool());
      QCOMPARE(rows->rowAt(header).value(QStringLiteral("first")).toInt(), 6);
      QCOMPARE(rows->monthOfRow(header + 1).value(QStringLiteral("key")).toString(), QStringLiteral("2025-09"));
      QCOMPARE(rows->headerRowOfMonth(QStringLiteral("1999-01")), -1);
      QVERIFY(rows->monthOfRow(-1).isEmpty());
    }

    // Narrow columns change the rows but not the sections.
    rows->setColumns(2);
    rows->rebuildNow();
    QCOMPARE(rows->rowAt(1).value(QStringLiteral("count")).toInt(), 2);
    QCOMPARE(rows->rowAt(2).value(QStringLiteral("first")).toInt(), 2);
    rows->setColumns(4);
    rows->rebuildNow();

    // Compact tiles group every month.
    rows->setCompact(true);
    rows->rebuildNow();
    QCOMPARE(rows->sectionCount(), today.month() == yesterday.month() ? 3 : 4);
    QCOMPARE(rows->computeSections().last().label,
             locale.toString(QDate(2025, 8, 1), QStringLiteral("MMMM yyyy")));
    rows->setCompact(false);
    rows->rebuildNow();

    // Oldest first runs the same sections the other way.
    proxy.setSortMode(CaptureFilterModel::OldestFirst);
    rows->rebuildNow();
    QCOMPARE(rows->computeSections().first().label,
             locale.toString(QDate(2025, 8, 1), QStringLiteral("MMMM yyyy")));
    QCOMPARE(rows->computeSections().last().label, QStringLiteral("Today"));

    // Name, size and rating sorts are one flat grid.
    for (const int sort : {int(CaptureFilterModel::NameAscending), int(CaptureFilterModel::LargestFirst),
                           int(CaptureFilterModel::RatingFirst)}) {
      proxy.setSortMode(sort);
      QCOMPARE(rows->mode(), int(SectionRows::NoSections));
      rows->rebuildNow();
      QCOMPARE(rows->rowCount(), 0);
    }
    proxy.setSortMode(CaptureFilterModel::NewestFirst);
    rows->rebuildNow();

    // A search narrows the sections to what it shows, and clearing it brings
    // back the same sections, whatever today's date makes of them.
    const QStringList unsearched = labels();
    proxy.setSearchText(QStringLiteral("2025-09-14"));
    rows->rebuildNow();
    QCOMPARE(labels(), QStringList({day(QDate(2025, 9, 14)) + QStringLiteral(":0:3")}));
    proxy.setSearchText({});
    rows->rebuildNow();
    QCOMPARE(labels(), unsearched);

    // A rebuild with nothing new reports nothing.
    QSignalSpy inserted(rows, &QAbstractItemModel::rowsInserted);
    QSignalSpy removed(rows, &QAbstractItemModel::rowsRemoved);
    QSignalSpy changed(rows, &QAbstractItemModel::dataChanged);
    rows->rebuildNow();
    QVERIFY(inserted.isEmpty() && removed.isEmpty() && changed.isEmpty());

    // An embedded original date moves a photo to its day: EXIF holds the
    // camera's wall clock, so 23:30 on 14 September stays on that day.
    QImage photo(8, 8, QImage::Format_RGB32);
    photo.fill(Qt::darkRed);
    const QString camera = dir.filePath(QStringLiteral("camera.png"));
    QVERIFY(photo.save(camera));
    model.refresh();
    QTRY_VERIFY_WITH_TIMEOUT(model.rowOf(camera) >= 0, 5000);
    const CaptureRecord& record = model.recordAt(model.rowOf(camera));
    const QDateTime original = MediaMetadataIndex::parseImageDate("2025:09:14 23:30:00\n");
    model.applyMetadata({{camera, record.modified, record.bytes, original, record.device, record.inode}});
    QTRY_COMPARE_WITH_TIMEOUT(proxy.rowOf(camera), 6, 2000);
    rows->rebuildNow();
    QCOMPARE(rows->sectionOfItem(6).value(QStringLiteral("label")).toString(), day(QDate(2025, 9, 14)));
    QCOMPARE(rows->sectionOfItem(6).value(QStringLiteral("count")).toInt(), 4);
    QCOMPARE(proxy.data(proxy.index(6, 0), CaptureRoles::DateLabelRole).toString(),
             locale.toString(QDate(2025, 9, 14), QStringLiteral("d MMM yyyy")));
    QVERIFY(proxy.data(proxy.index(0, 0), CaptureRoles::DateLabelRole).toString().isEmpty());

    // A video's zoned creation time lands on the local day it was taken:
    // 23:30 UTC on 1 March is still 1 March in New York and already 2 March
    // in Tokyo, and the section follows the sort either way.
    const QByteArray hadZone = qgetenv("TZ");
    const bool zoneWasSet = qEnvironmentVariableIsSet("TZ");
    const auto restoreZone = qScopeGuard([&] {
      if (zoneWasSet) qputenv("TZ", hadZone);
      else qunsetenv("TZ");
      tzset();
    });
    const QString clip = dir.filePath(QStringLiteral("clip.png"));
    QVERIFY(photo.save(clip));
    const QString still = dir.filePath(QStringLiteral("still.png"));
    QVERIFY(photo.save(still));
    model.refresh();
    QTRY_VERIFY_WITH_TIMEOUT(model.rowOf(clip) >= 0 && model.rowOf(still) >= 0, 5000);
    const QByteArray zoned = R"({"format":{"tags":{"creation_time":"2026-03-01T23:30:00Z"}}})";
    // Two columns keep two single March days as day sections.
    rows->setColumns(2);
    for (const auto& [zone, expected] : {std::pair{"America/New_York", QDate(2026, 3, 1)},
                                         std::pair{"Asia/Tokyo", QDate(2026, 3, 2)}}) {
      qputenv("TZ", zone);
      tzset();
      const QDateTime taken = MediaMetadataIndex::parseVideoDate(zoned);
      QCOMPARE(taken.date(), expected);
      const CaptureRecord& clipRecord = model.recordAt(model.rowOf(clip));
      model.applyMetadata({{clip, clipRecord.modified, clipRecord.bytes, taken, clipRecord.device,
                            clipRecord.inode}});
      const CaptureRecord& stillRecord = model.recordAt(model.rowOf(still));
      model.applyMetadata({{still, stillRecord.modified, stillRecord.bytes,
                            MediaMetadataIndex::parseImageDate("2026:03:01 12:00:00\n"),
                            stillRecord.device, stillRecord.inode}});
      QTRY_VERIFY_WITH_TIMEOUT(model.recordAt(model.rowOf(clip)).captured == taken, 2000);
      rows->rebuildNow();
      const int clipRow = proxy.rowOf(clip);
      const int stillRow = proxy.rowOf(still);
      QVERIFY(clipRow >= 0 && stillRow >= 0);
      QCOMPARE(rows->sectionOfItem(clipRow).value(QStringLiteral("label")).toString(), day(expected));
      QCOMPARE(rows->sectionOfItem(stillRow).value(QStringLiteral("label")).toString(),
               day(QDate(2026, 3, 1)));
      const bool together = expected == QDate(2026, 3, 1);
      QCOMPARE(rows->sectionOfItem(clipRow).value(QStringLiteral("first")) ==
                   rows->sectionOfItem(stillRow).value(QStringLiteral("first")),
               together);
      // Newest first, the later moment comes first in either zone.
      QVERIFY(clipRow < stillRow);
    }

    // Similar pictures replace the dates with their sets.
    proxy.setSimilarOnly(true);
    QCOMPARE(rows->mode(), int(SectionRows::ReviewSections));
    proxy.setSimilarOnly(false);
    QCOMPARE(rows->mode(), int(SectionRows::DateSections));
    rows->setActive(false);
    rows->rebuildNow();
    QCOMPARE(rows->rowCount(), 0);
  }

  void visuallySimilarPicturesAreSuggestedWithoutGroupingDifferentColour() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    for (const char* name : {"OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR", "OMARCHY_SCREENRECORD_DIR",
                             "XDG_PICTURES_DIR", "XDG_VIDEOS_DIR"}) {
      QVERIFY(qputenv(name, dir.path().toUtf8()));
    }

    QImage source(320, 240, QImage::Format_RGB32);
    QPainter painter(&source);
    QLinearGradient gradient(0, 0, source.width(), source.height());
    gradient.setColorAt(0, QColor(24, 70, 130));
    gradient.setColorAt(1, QColor(230, 190, 80));
    painter.fillRect(source.rect(), gradient);
    painter.setPen(QPen(Qt::white, 12));
    painter.drawEllipse(QRect(70, 45, 180, 150));
    painter.drawLine(20, 210, 300, 30);
    painter.end();
    const QString original = dir.filePath(QStringLiteral("original.png"));
    const QString recompressed = dir.filePath(QStringLiteral("recompressed.jpg"));
    const QString different = dir.filePath(QStringLiteral("different.png"));
    QVERIFY(source.save(original, "PNG"));
    QVERIFY(source.scaled(640, 480, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                .save(recompressed, "JPG", 58));
    QImage other(320, 240, QImage::Format_RGB32);
    other.fill(QColor(220, 20, 30));
    QVERIFY(other.save(different, "PNG"));

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QSignalSpy scanned(&model, &CaptureModel::countChanged);
    QVERIFY(scanned.wait(5000));
    QCOMPARE(model.rowCount(), 3);

    CaptureFilterModel proxy;
    proxy.setSourceModel(&model);
    SimilarityIndex similarities(&model);
    connect(&similarities, &SimilarityIndex::groupsChanged, &proxy,
            [&] { proxy.setSimilarGroups(similarities.groups()); });
    proxy.setSimilarOnly(true);
    similarities.setActive(true);
    QTRY_COMPARE_WITH_TIMEOUT(similarities.groupCount(), 1, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!similarities.scanning(), 5000);
    QCOMPARE(similarities.similarCount(), 2);
    QCOMPARE(proxy.count(), 2);
    QVERIFY(proxy.rowOf(original) >= 0);
    QVERIFY(proxy.rowOf(recompressed) >= 0);
    QCOMPARE(proxy.rowOf(different), -1);
    QCOMPARE(proxy.gridLabelAt(0), QStringLiteral("Similar set 1 of 1"));
    // The compare view needs the whole set, itself included, and an unrelated
    // picture reports none.
    QCOMPARE(similarities.groupPaths(original), QStringList({original, recompressed}));
    QVERIFY(similarities.groupPaths(different).isEmpty());
  }

  // Exact duplicates are sectioned per set as similar sets are. Once another
  // filter leaves a set with one member it drops out, since there is nothing
  // left to compare it with. Find similar narrows the review to one set.
  void reviewSetsAreSectionedAndNeverShowASetOfOne() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    for (const char* name : {"OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR", "OMARCHY_SCREENRECORD_DIR",
                             "XDG_PICTURES_DIR", "XDG_VIDEOS_DIR"}) {
      QVERIFY(qputenv(name, dir.path().toUtf8()));
    }
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("iceland")));
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("misc")));
    const QString glacier = dir.filePath(QStringLiteral("iceland/glacier.png"));
    const QString copy = dir.filePath(QStringLiteral("misc/glacier-copy.png"));
    const QString falls = dir.filePath(QStringLiteral("iceland/falls.png"));
    const QString fallsAgain = dir.filePath(QStringLiteral("iceland/falls-2.png"));
    const QString alone = dir.filePath(QStringLiteral("iceland/alone.png"));
    int shade = 10;
    for (const QString& path : {glacier, copy, falls, fallsAgain, alone}) {
      QImage image(32, 24, QImage::Format_RGB32);
      image.fill(QColor(shade, 80, 120));
      shade += 40;
      QVERIFY(image.save(path, "PNG"));
    }

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QTRY_COMPARE_WITH_TIMEOUT(model.rowCount(), 5, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!model.scanning(), 5000);
    CaptureFilterModel proxy;
    proxy.setSourceModel(&model);
    auto* rows = qobject_cast<SectionRows*>(proxy.sectionRows());
    QVERIFY(rows);
    rows->setActive(true);
    const QHash<QString, QString> groups = {
        {glacier, QStringLiteral("a")}, {copy, QStringLiteral("a")},
        {falls, QStringLiteral("b")}, {fallsAgain, QStringLiteral("b")}};
    proxy.setDuplicateGroups(groups);
    proxy.setSimilarGroups(groups);
    const auto labels = [&] {
      rows->rebuildNow();
      QStringList result;
      for (const SectionRows::Section& section : rows->computeSections()) {
        result.append(section.label + u':' + QString::number(section.count));
      }
      return result;
    };

    proxy.setDuplicatesOnly(true);
    QCOMPARE(rows->mode(), int(SectionRows::ReviewSections));
    QCOMPARE(proxy.count(), 4);
    QCOMPARE(labels(), QStringList({QStringLiteral("Exact match 1:2"),
                                    QStringLiteral("Exact match 2:2")}));
    // In one folder the glacier's copy is out of scope, so its set goes.
    proxy.setFolderFilter(dir.filePath(QStringLiteral("iceland")));
    QCOMPARE(proxy.count(), 2);
    QCOMPARE(proxy.rowOf(glacier), -1);
    QCOMPARE(labels(), QStringList({QStringLiteral("Exact match 1:2")}));
    proxy.setSimilarOnly(true);
    QCOMPARE(proxy.count(), 2);
    QCOMPARE(labels(), QStringList({QStringLiteral("Similar set 1:2")}));
    // A search that leaves one of each set leaves nothing to review.
    proxy.setFolderFilter({});
    proxy.setSearchText(QStringLiteral("glacier.png"));
    proxy.commitPendingSearch();
    QCOMPARE(proxy.count(), 0);
    QCOMPARE(proxy.emptyReason(), QStringLiteral("similar"));
    proxy.setSearchText({});
    proxy.commitPendingSearch();
    QCOMPARE(proxy.count(), 4);

    // Find similar: only the set holding that picture, or nothing.
    proxy.setSimilarOnly(false);
    proxy.setSimilarTo(copy);
    QVERIFY(proxy.similarOnly());
    QCOMPARE(proxy.count(), 2);
    QVERIFY(proxy.rowOf(glacier) >= 0 && proxy.rowOf(copy) >= 0);
    proxy.setSimilarTo(falls);
    QCOMPARE(proxy.count(), 2);
    QVERIFY(proxy.rowOf(fallsAgain) >= 0);
    proxy.setSimilarTo(alone);
    QCOMPARE(proxy.count(), 0);
    QCOMPARE(proxy.emptyReason(), QStringLiteral("similar"));
    // Leaving the review forgets the picture.
    proxy.setSimilarOnly(false);
    QVERIFY(proxy.similarTo().isEmpty());
    QVERIFY(!proxy.findingSimilar());
    QCOMPARE(proxy.count(), 5);
    proxy.setSimilarTo(glacier);
    proxy.setDuplicatesOnly(true);
    QVERIFY(proxy.similarTo().isEmpty());
    QVERIFY(!proxy.findingSimilar());
    QCOMPARE(proxy.count(), 4);
    proxy.setDuplicatesOnly(false);

    // Find similar shows the whole set whatever the view was narrowed to,
    // and leaving its review puts that view back.
    const QString iceland = dir.filePath(QStringLiteral("iceland"));
    proxy.setKindFilter(int(CaptureRecord::Recording));
    proxy.setFavoritesOnly(true);
    proxy.setMinimumRating(3);
    proxy.setFolderFilter(iceland);
    proxy.setSearchText(QStringLiteral("glacier"));
    proxy.commitPendingSearch();
    QCOMPARE(proxy.count(), 0);
    QSignalSpy kinds(&proxy, &CaptureFilterModel::kindFilterChanged);
    proxy.findSimilar(copy);
    QVERIFY(proxy.findingSimilar());
    QCOMPARE(proxy.count(), 2);
    QVERIFY(proxy.rowOf(glacier) >= 0 && proxy.rowOf(copy) >= 0);
    QCOMPARE(proxy.kindFilter(), int(CaptureFilterModel::kAllKinds));
    QVERIFY(!proxy.favoritesOnly());
    QCOMPARE(proxy.minimumRating(), 0);
    QVERIFY(proxy.folderFilter().isEmpty());
    QVERIFY(proxy.searchText().isEmpty());
    QVERIFY(kinds.count() >= 1);
    // Another picture's set in the same review keeps the view to go back to.
    proxy.findSimilar(falls);
    QCOMPARE(proxy.count(), 2);
    proxy.setSimilarOnly(false);
    QVERIFY(!proxy.findingSimilar());
    QVERIFY(!proxy.similarOnly());
    QCOMPARE(proxy.kindFilter(), int(CaptureRecord::Recording));
    QVERIFY(proxy.favoritesOnly());
    QCOMPARE(proxy.minimumRating(), 3);
    QCOMPARE(proxy.folderFilter(), iceland);
    QCOMPARE(proxy.searchText(), QStringLiteral("glacier"));
    QCOMPARE(proxy.count(), 0);
    // Clearing every filter during the review forgets the old view.
    proxy.findSimilar(copy);
    proxy.clearFacets(true);
    QVERIFY(!proxy.findingSimilar());
    QVERIFY(proxy.folderFilter().isEmpty());
    QVERIFY(proxy.searchText().isEmpty());
    proxy.setKindFilter(CaptureFilterModel::kAllKinds);
    proxy.setFavoritesOnly(false);
    QCOMPARE(proxy.count(), 5);
  }

  // A corpus of generated pictures: copies of one picture that were resized,
  // recompressed or brightened belong together; different screenshots of
  // text, and different text documents, never do.
  void similarPicturesMatchCopiesButNotDifferentTextScreenshots() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QStringList paths;
    const auto save = [&](const QImage& image, const QString& name, const char* format = nullptr,
                          int quality = -1) {
      const QString path = dir.filePath(name);
      if (!image.save(path, format, quality)) return false;
      paths.append(path);
      return true;
    };
    const QImage photoA = photoScene(11);
    const QImage photoB = photoScene(24);
    QVERIFY(save(photoA, QStringLiteral("a.png")));
    QVERIFY(save(photoA.scaled(480, 320, Qt::IgnoreAspectRatio, Qt::SmoothTransformation),
                 QStringLiteral("a-half.png")));
    QVERIFY(save(photoA, QStringLiteral("a-recompressed.jpg"), "JPG", 55));
    QVERIFY(save(brightened(photoA), QStringLiteral("a-brighter.png")));
    QVERIFY(save(photoB, QStringLiteral("b.png")));
    QVERIFY(save(photoB.scaled(640, 427, Qt::IgnoreAspectRatio, Qt::SmoothTransformation),
                 QStringLiteral("b-small.jpg"), "JPG", 70));
    for (quint32 seed = 0; seed < 6; ++seed) {
      QVERIFY(save(terminalShot(100 + seed), QStringLiteral("term-%1.png").arg(seed)));
    }
    QVERIFY(save(terminalShot(100).scaled(640, 360, Qt::IgnoreAspectRatio,
                                          Qt::SmoothTransformation),
                 QStringLiteral("term-0-half.png")));
    QVERIFY(save(terminalShot(100), QStringLiteral("term-0-recompressed.jpg"), "JPG", 60));
    for (quint32 seed = 0; seed < 3; ++seed) {
      QVERIFY(save(documentShot(200 + seed), QStringLiteral("doc-%1.png").arg(seed)));
    }

    QList<SimilarityIndex::Signature> signatures;
    for (const QString& path : std::as_const(paths)) {
      signatures.append(SimilarityIndex::signatureOf(path));
      QVERIFY2(signatures.last().valid, qPrintable(path));
    }
    QVERIFY(signatures[paths.indexOf(dir.filePath(QStringLiteral("term-0.png")))].textLike());
    QVERIFY(signatures[paths.indexOf(dir.filePath(QStringLiteral("doc-0.png")))].textLike());
    QVERIFY(!signatures[paths.indexOf(dir.filePath(QStringLiteral("a.png")))].textLike());

    const auto named = [&](int strictness) {
      QList<QStringList> sets;
      for (const QList<int>& set : SimilarityIndex::group(signatures, {}, strictness)) {
        QStringList names;
        for (int index : set) names.append(QFileInfo(paths[index]).fileName());
        names.sort();
        sets.append(names);
      }
      std::sort(sets.begin(), sets.end());
      return sets;
    };
    const QList<QStringList> expected = {
        {QStringLiteral("a-brighter.png"), QStringLiteral("a-half.png"),
         QStringLiteral("a-recompressed.jpg"), QStringLiteral("a.png")},
        {QStringLiteral("b-small.jpg"), QStringLiteral("b.png")},
        {QStringLiteral("term-0-half.png"), QStringLiteral("term-0-recompressed.jpg"),
         QStringLiteral("term-0.png")},
    };
    QCOMPARE(named(SimilarityIndex::Normal), expected);
    // Looser still never joins different text; stricter still keeps exact
    // resizes and recompressions.
    for (const QStringList& set : named(SimilarityIndex::Loose)) {
      QVERIFY2(set.filter(QStringLiteral("doc-")).size() <= 1, qPrintable(set.join(u' ')));
      QVERIFY2(set.filter(QRegularExpression(QStringLiteral("^term-[1-5]"))).isEmpty() ||
                   set.filter(QStringLiteral("term-")).size() == 1,
               qPrintable(set.join(u' ')));
    }
    const QList<QStringList> strict = named(SimilarityIndex::Strict);
    QVERIFY(std::any_of(strict.cbegin(), strict.cend(), [](const QStringList& set) {
      return set.contains(QStringLiteral("a.png")) && set.contains(QStringLiteral("a-half.png"));
    }));
    QVERIFY(std::any_of(strict.cbegin(), strict.cend(), [](const QStringList& set) {
      return set.contains(QStringLiteral("term-0.png")) &&
             set.contains(QStringLiteral("term-0-half.png"));
    }));

    // Recognized text that disagrees keeps two copies of a layout apart, and
    // agreeing text does not.
    const auto& term = signatures[paths.indexOf(dir.filePath(QStringLiteral("term-0.png")))];
    const auto& half = signatures[paths.indexOf(dir.filePath(QStringLiteral("term-0-half.png")))];
    const QStringList commit = SimilarityIndex::wordsOf(QStringLiteral("git commit push origin main"));
    const QStringList docker = SimilarityIndex::wordsOf(QStringLiteral("docker compose up build logs"));
    QVERIFY(SimilarityIndex::matches(term, half, commit, commit, SimilarityIndex::Normal));
    QVERIFY(!SimilarityIndex::matches(term, half, commit, docker, SimilarityIndex::Normal));
    QVERIFY(SimilarityIndex::matches(term, half, {}, docker, SimilarityIndex::Normal));
  }

  // A~B and B~C must not put A with C: a set holds only pictures that all
  // match one another.
  void similarSetsDoNotChainThroughAMiddlePicture() {
    QRandomGenerator random(7);
    std::array<double, 1024> x{};
    std::array<double, 1024> y{};
    for (int index = 0; index < 1024; ++index) {
      const double first = random.generateDouble() - 0.5;
      const double second = random.generateDouble() - 0.5;
      x[index] = first;
      // Correlated about 0.7 with x.
      y[index] = 0.7 * first + 0.714 * second;
    }
    const auto signature = [](const std::array<double, 1024>& values) {
      SimilarityIndex::Signature result;
      result.valid = true;
      result.width = 640;
      result.height = 480;
      result.red = result.green = result.blue = 120;
      result.flatness = 20;
      result.chroma = 80;
      result.hash = 0x0123456789abcdefULL;
      result.thumbnail.resize(1024);
      for (int index = 0; index < 1024; ++index) {
        result.thumbnail[index] = char(std::clamp(int(128 + values[index] * 180), 0, 255));
      }
      result.prepare();
      return result;
    };
    std::array<double, 1024> middle{};
    for (int index = 0; index < 1024; ++index) middle[index] = (x[index] + y[index]) / 2;
    const SimilarityIndex::Signature a = signature(x);
    const SimilarityIndex::Signature b = signature(middle);
    const SimilarityIndex::Signature c = signature(y);
    QVERIFY(SimilarityIndex::matches(a, b, {}, {}, SimilarityIndex::Normal));
    QVERIFY(SimilarityIndex::matches(b, c, {}, {}, SimilarityIndex::Normal));
    QVERIFY(!SimilarityIndex::matches(a, c, {}, {}, SimilarityIndex::Normal));

    const QList<QList<int>> sets = SimilarityIndex::group({a, b, c}, {}, SimilarityIndex::Normal);
    QCOMPARE(sets.size(), 1);
    QCOMPARE(sets.first().size(), 2);
    QVERIFY(sets.first().contains(1));
  }

  // Thousands of near-identical pictures, as screenshots of one terminal
  // are, group in bounded time and memory rather than one comparison and one
  // link per pair. Both a run that matches and one that does not used to grow
  // with the square of the count; 20,000 matching took gigabytes.
  void similarGroupingStaysBoundedForThousandsOfNearIdenticalPictures() {
    constexpr int kCount = 20000;
    const auto pictures = [](bool matching) {
      QRandomGenerator random(matching ? 3 : 4);
      QList<SimilarityIndex::Signature> signatures;
      signatures.reserve(kCount);
      for (int index = 0; index < kCount; ++index) {
        SimilarityIndex::Signature signature;
        signature.valid = true;
        signature.width = 1920;
        signature.height = 1080;
        signature.red = signature.green = signature.blue = 35;
        signature.flatness = 220;
        signature.chroma = 5;
        // Dark screens whose hashes differ by a bit or two.
        signature.hash = quint64(1) << random.bounded(64);
        signature.thumbnail.resize(1024);
        for (int pixel = 0; pixel < 1024; ++pixel) {
          // One screen with a little noise, or a different screen each time.
          const bool lit = matching ? pixel % 10 == 0 : random.bounded(10) == 0;
          signature.thumbnail[pixel] =
              char(30 + (lit ? 150 : 0) + (matching ? int(random.bounded(3)) : 0));
        }
        signature.prepare();
        signatures.append(signature);
      }
      return signatures;
    };
    // Peak resident memory in KiB, after resetting it to the current size
    // when `reset`. -1 when the kernel does not offer it.
    const auto peak = [](bool reset) -> qint64 {
      if (reset) {
        QFile clear(QStringLiteral("/proc/self/clear_refs"));
        if (!clear.open(QIODevice::WriteOnly) || clear.write("5") != 1) return -1;
      }
      QFile status(QStringLiteral("/proc/self/status"));
      if (!status.open(QIODevice::ReadOnly)) return -1;
      for (const QByteArray& line : status.readAll().split('\n')) {
        if (line.startsWith("VmHWM:")) return line.mid(6).trimmed().split(' ').first().toLongLong();
      }
      return -1;
    };
#if defined(__SANITIZE_ADDRESS__)
    // The sanitizer keeps freed memory in quarantine and shadows the rest.
    constexpr qint64 kBudgetMiB = 1024;
#else
    constexpr qint64 kBudgetMiB = 256;
#endif
    for (const bool matching : {true, false}) {
      const QList<SimilarityIndex::Signature> signatures = pictures(matching);
      std::atomic_bool cancel = false;
      std::promise<void> finished;
      std::thread watchdog([&cancel, done = finished.get_future()] {
        if (done.wait_for(std::chrono::seconds(60)) == std::future_status::timeout) cancel = true;
      });
      const qint64 before = peak(true);
      QElapsedTimer timer;
      timer.start();
      const QList<QList<int>> sets =
          SimilarityIndex::group(signatures, {}, SimilarityIndex::Normal, &cancel);
      const qint64 elapsed = timer.elapsed();
      const qint64 after = peak(false);
      finished.set_value();
      watchdog.join();
      const qint64 growth = before >= 0 && after >= 0 ? (after - before) / 1024 : -1;
      qInfo("Grouped %d near-identical %s pictures in %lld ms, peak memory +%lld MiB", kCount,
            matching ? "matching" : "different", elapsed, growth);
      QVERIFY2(!cancel.load(), "grouping took over a minute");
      if (growth >= 0) QVERIFY2(growth < kBudgetMiB, qPrintable(QString::number(growth)));
      if (matching) {
        QCOMPARE(sets.size(), 1);
        QCOMPARE(sets.first().size(), kCount);
      } else {
        QVERIFY(sets.isEmpty());
      }
    }
  }

  // Loose lets photos be ten bits apart, and two such hashes need not agree
  // on any whole byte, so pairing has to look further than one byte.
  void looseSimilarityFindsPhotosWhoseHashesShareNoByte() {
    QRandomGenerator random(11);
    SimilarityIndex::Signature photo;
    photo.valid = true;
    photo.width = 4000;
    photo.height = 3000;
    photo.red = 140;
    photo.green = 120;
    photo.blue = 90;
    photo.flatness = 20;
    photo.chroma = 80;
    photo.hash = 0x5a5a5a5a5a5a5a5aULL;
    photo.thumbnail.resize(1024);
    for (int pixel = 0; pixel < 1024; ++pixel) {
      photo.thumbnail[pixel] = char((pixel % 32) * 6 + (pixel / 32) * 2 + random.bounded(8));
    }
    photo.prepare();
    SimilarityIndex::Signature edited = photo;
    // Nine bits apart, one or two in every byte.
    edited.hash = photo.hash ^ 0x0101010101010101ULL ^ 0x2ULL;
    QCOMPARE(std::popcount(photo.hash ^ edited.hash), 9);
    QVERIFY(!SimilarityIndex::matches(photo, edited, {}, {}, SimilarityIndex::Normal));
    QVERIFY(SimilarityIndex::matches(photo, edited, {}, {}, SimilarityIndex::Loose));
    QCOMPARE(SimilarityIndex::group({photo, edited}, {}, SimilarityIndex::Loose),
             QList<QList<int>>({{0, 1}}));
    QVERIFY(SimilarityIndex::group({photo, edited}, {}, SimilarityIndex::Normal).isEmpty());
  }

  // Copies of one picture that collapse together still never chain a set
  // through a middle picture, and a picture that matches only some of the
  // copies stays out of their set.
  void collapsedCopiesStillNeedEveryPairToMatch() {
    QRandomGenerator random(5);
    std::array<double, 1024> base{};
    std::array<double, 1024> drift{};
    for (int index = 0; index < 1024; ++index) {
      base[index] = random.generateDouble() - 0.5;
      drift[index] = random.generateDouble() - 0.5;
    }
    const auto signature = [&](double amount, double noise) {
      SimilarityIndex::Signature result;
      result.valid = true;
      result.width = 640;
      result.height = 480;
      result.red = result.green = result.blue = 120;
      result.flatness = 20;
      result.chroma = 80;
      result.hash = 0x0123456789abcdefULL;
      result.thumbnail.resize(1024);
      for (int index = 0; index < 1024; ++index) {
        const double value = base[index] + amount * drift[index] +
                             noise * (random.generateDouble() - 0.5);
        result.thumbnail[index] = char(std::clamp(int(128 + value * 120), 0, 255));
      }
      result.prepare();
      return result;
    };
    QList<SimilarityIndex::Signature> signatures;
    for (int copy = 0; copy < 12; ++copy) signatures.append(signature(0, 0.01));
    // Drifted far enough to match the copies, but not the far picture.
    signatures.append(signature(0.32, 0));
    signatures.append(signature(0.64, 0));
    QVERIFY(SimilarityIndex::matches(signatures[0], signatures[12], {}, {}, SimilarityIndex::Normal));
    QVERIFY(SimilarityIndex::matches(signatures[12], signatures[13], {}, {}, SimilarityIndex::Normal));
    QVERIFY(!SimilarityIndex::matches(signatures[0], signatures[13], {}, {}, SimilarityIndex::Normal));
    QList<QList<int>> looser;
    const QList<QList<int>> sets =
        SimilarityIndex::group(signatures, {}, SimilarityIndex::Normal, nullptr, &looser);
    QCOMPARE(looser.size(), sets.size());
    QList<QList<int>> cores;
    for (qsizetype at = 0; at < sets.size(); ++at) {
      QList<int> core = sets[at];
      core.removeIf([&](int index) { return looser[at].contains(index); });
      for (int a : core) {
        for (int b : core) {
          QVERIFY(a == b || SimilarityIndex::matches(signatures[a], signatures[b], {}, {},
                                                     SimilarityIndex::Normal));
        }
      }
      // A looser member matches one of the set and is within Loose of all.
      for (int loose : looser[at]) {
        QVERIFY(std::any_of(core.cbegin(), core.cend(), [&](int member) {
          return SimilarityIndex::matches(signatures[loose], signatures[member], {}, {},
                                          SimilarityIndex::Normal);
        }));
        for (int member : core) {
          QVERIFY(SimilarityIndex::matches(signatures[loose], signatures[member], {}, {},
                                           SimilarityIndex::Loose));
        }
      }
      cores.append(core);
    }
    QVERIFY(std::any_of(cores.cbegin(), cores.cend(), [](const QList<int>& core) {
      return core.size() >= 12 && core.contains(0) && core.contains(11) && !core.contains(13);
    }));
  }

  // A burst whose middle frames match one another and whose ends match only
  // their neighbours: at Normal complete linkage keeps the middle three, and
  // the ends join as looser members because they are within Loose of every
  // one of them. Strict and Loose have no looser members, so their sets are
  // what complete linkage alone makes, as before looser members existed.
  // The order of the pictures does not matter.
  void burstEndsJoinTheirSetAsLooserMembers() {
    QRandomGenerator random(13);
    // Two patterns of the same spread with nothing in common, so a frame at
    // angle t, cos t of one plus sin t of the other, correlates with a frame
    // at angle u by cos(t - u).
    std::array<double, 1024> base{};
    std::array<double, 1024> pan{};
    std::array<double, 1024> other{};
    for (int index = 0; index < 1024; ++index) {
      base[index] = random.generateDouble() - 0.5;
      pan[index] = random.generateDouble() - 0.5;
      other[index] = random.generateDouble() - 0.5;
    }
    const auto centre = [](std::array<double, 1024>& values) {
      const double mean = std::accumulate(values.cbegin(), values.cend(), 0.0) / 1024;
      for (double& value : values) value -= mean;
    };
    const auto dot = [](const std::array<double, 1024>& a, const std::array<double, 1024>& b) {
      return std::inner_product(a.cbegin(), a.cend(), b.cbegin(), 0.0);
    };
    centre(base);
    centre(pan);
    const double along = dot(pan, base) / dot(base, base);
    for (int index = 0; index < 1024; ++index) pan[index] -= along * base[index];
    const double scale = std::sqrt(dot(base, base) / dot(pan, pan));
    for (double& value : pan) value *= scale;
    const auto frame = [&](double angle, bool scene) {
      SimilarityIndex::Signature result;
      result.valid = true;
      result.width = 640;
      result.height = 480;
      result.red = result.green = result.blue = 120;
      result.flatness = 20;
      result.chroma = 80;
      result.hash = 0x0123456789abcdefULL;
      result.thumbnail.resize(1024);
      for (int index = 0; index < 1024; ++index) {
        const double value = scene ? std::cos(angle) * base[index] + std::sin(angle) * pan[index]
                                   : other[index];
        result.thumbnail[index] = char(std::clamp(int(128 + value * 120), 0, 255));
      }
      result.prepare();
      return result;
    };
    // Normal reaches 0.45 apart, Loose 0.57. The ends are 0.2 from their
    // neighbour and 0.5 from the far end of the middle three.
    QList<SimilarityIndex::Signature> burst;
    for (const double angle : {0.0, 0.2, 0.35, 0.5, 0.7}) burst.append(frame(angle, true));
    burst.append(frame(0, false));
    QVERIFY(SimilarityIndex::matches(burst[0], burst[1], {}, {}, SimilarityIndex::Normal));
    QVERIFY(SimilarityIndex::matches(burst[1], burst[3], {}, {}, SimilarityIndex::Normal));
    QVERIFY(!SimilarityIndex::matches(burst[0], burst[3], {}, {}, SimilarityIndex::Normal));
    QVERIFY(SimilarityIndex::matches(burst[0], burst[3], {}, {}, SimilarityIndex::Loose));
    QVERIFY(!SimilarityIndex::matches(burst[1], burst[4], {}, {}, SimilarityIndex::Normal));
    QVERIFY(!SimilarityIndex::matches(burst[0], burst[4], {}, {}, SimilarityIndex::Loose));

    QList<QList<int>> looser;
    QCOMPARE(SimilarityIndex::group(burst, {}, SimilarityIndex::Normal, nullptr, &looser),
             QList<QList<int>>({{0, 1, 2, 3, 4}}));
    QCOMPARE(looser, QList<QList<int>>({{0, 4}}));
    QCOMPARE(SimilarityIndex::group(burst, {}, SimilarityIndex::Strict, nullptr, &looser),
             QList<QList<int>>({{1, 2, 3}}));
    QCOMPARE(looser, QList<QList<int>>({{}}));
    // At Loose either end reaches the middle three but not the other end, so
    // linkage takes one of them, every pair matching, and nothing more.
    const QList<QList<int>> loose =
        SimilarityIndex::group(burst, {}, SimilarityIndex::Loose, nullptr, &looser);
    QCOMPARE(loose.size(), 1);
    QCOMPARE(loose.first().size(), 4);
    QVERIFY(loose.first().contains(1) && loose.first().contains(2) && loose.first().contains(3));
    for (int a : loose.first()) {
      for (int b : loose.first()) {
        QVERIFY(a == b || SimilarityIndex::matches(burst[a], burst[b], {}, {}, SimilarityIndex::Loose));
      }
    }
    QCOMPARE(looser, QList<QList<int>>({{}}));

    QList<SimilarityIndex::Signature> reversed(burst.crbegin(), burst.crend());
    QCOMPARE(SimilarityIndex::group(reversed, {}, SimilarityIndex::Normal, nullptr, &looser),
             QList<QList<int>>({{1, 2, 3, 4, 5}}));
    QCOMPARE(looser, QList<QList<int>>({{1, 5}}));
  }

  // Hashes survive a relaunch, keyed by path, size and modification time, and
  // a changed or unreadable cache only costs a fresh read.
  void similarityAndDuplicateHashesPersistInTheCache() {
    QTemporaryDir dir;
    QTemporaryDir cache;
    QVERIFY(dir.isValid() && cache.isValid());
    const QByteArray previousCache = qgetenv("XDG_CACHE_HOME");
    const auto restore = qScopeGuard([&] {
      previousCache.isNull() ? qunsetenv("XDG_CACHE_HOME")
                             : qputenv("XDG_CACHE_HOME", previousCache);
    });
    QVERIFY(qputenv("XDG_CACHE_HOME", cache.path().toUtf8()));
    for (const char* name : {"OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR", "OMARCHY_SCREENRECORD_DIR",
                             "XDG_PICTURES_DIR", "XDG_VIDEOS_DIR"}) {
      QVERIFY(qputenv(name, dir.path().toUtf8()));
    }
    const QImage scene = photoScene(5);
    QVERIFY(scene.save(dir.filePath(QStringLiteral("scene.png"))));
    QVERIFY(scene.scaled(480, 320).save(dir.filePath(QStringLiteral("scene-small.png"))));
    QVERIFY(QFile::copy(dir.filePath(QStringLiteral("scene.png")),
                        dir.filePath(QStringLiteral("scene-copy.png"))));
    QVERIFY(photoScene(9).save(dir.filePath(QStringLiteral("other.png"))));

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QTRY_COMPARE_WITH_TIMEOUT(model.rowCount(), 4, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!model.scanning(), 5000);

    const auto scanSimilar = [&] {
      SimilarityIndex index(&model);
      index.setActive(true);
      [&] { QTRY_VERIFY_WITH_TIMEOUT(index.groupCount() == 1 && !index.scanning(), 10000); }();
      return index.lastDecoded();
    };
    const auto scanDuplicates = [&] {
      DuplicateIndex index(&model);
      index.setActive(true);
      [&] { QTRY_VERIFY_WITH_TIMEOUT(index.ready() && index.groupCount() == 1, 10000); }();
      return index.lastHashed();
    };

    QCOMPARE(scanSimilar(), 4);
    QVERIFY(QFileInfo(SimilarityIndex::cachePath()).isFile());
    QVERIFY(!(QFileInfo(SimilarityIndex::cachePath()).permissions() &
              (QFileDevice::ReadGroup | QFileDevice::ReadOther)));
    QCOMPARE(scanSimilar(), 0);
    QCOMPARE(scanDuplicates(), 2);
    QVERIFY(QFileInfo(DuplicateIndex::cachePath()).isFile());
    QCOMPARE(scanDuplicates(), 0);

    // A rewritten file is read again; the others still come from the cache.
    QVERIFY(photoScene(9).scaled(900, 600).save(dir.filePath(QStringLiteral("other.png"))));
    QFile touched(dir.filePath(QStringLiteral("other.png")));
    QVERIFY(touched.open(QIODevice::ReadWrite));
    QVERIFY(touched.setFileTime(QDateTime::currentDateTime().addSecs(5),
                                QFileDevice::FileModificationTime));
    touched.close();
    model.refresh();
    QTRY_VERIFY_WITH_TIMEOUT(!model.scanning(), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(
        model.recordAt(model.rowOf(dir.filePath(QStringLiteral("other.png")))).modified ==
            QFileInfo(dir.filePath(QStringLiteral("other.png"))).lastModified().toMSecsSinceEpoch(),
        5000);
    QCOMPARE(scanSimilar(), 1);

    // A damaged cache or one from another format is ignored, not trusted.
    writeSmallFile(SimilarityIndex::cachePath(), QByteArray("not a cache"));
    writeSmallFile(DuplicateIndex::cachePath(), QByteArray(64, '\x4f'));
    QCOMPARE(scanSimilar(), 4);
    QCOMPARE(scanDuplicates(), 2);

    // An explicit recheck reads everything again.
    SimilarityIndex index(&model);
    index.setActive(true);
    QTRY_VERIFY_WITH_TIMEOUT(index.groupCount() == 1 && !index.scanning(), 10000);
    QCOMPARE(index.lastDecoded(), 0);
    QSignalSpy scanning(&index, &SimilarityIndex::scanningChanged);
    index.refresh();
    QTRY_VERIFY_WITH_TIMEOUT(scanning.size() >= 2 && !index.scanning(), 10000);
    QCOMPARE(index.lastDecoded(), 4);
  }

  // Peripheral batteries (a wireless mouse, a game controller) say nothing
  // about the computer's power, and a desktop's empty USB-C port does not put
  // it on battery.
  void backgroundTextIndexIgnoresPeripheralBatteries() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto supply = [&](const QString& machine, const QString& name,
                            const QList<std::pair<QString, QByteArray>>& values) {
      for (const auto& [file, value] : values) {
        writeSmallFile(dir.filePath(machine + u'/' + name + u'/' + file), value + '\n');
      }
    };
    const auto mouse = [&](const QString& machine) {
      supply(machine, QStringLiteral("hidpp_battery_0"),
             {{QStringLiteral("type"), "Battery"},
              {QStringLiteral("status"), "Discharging"},
              {QStringLiteral("scope"), "Device"}});
    };
    mouse(QStringLiteral("desktop"));
    QVERIFY(!OcrIndex::onBattery(dir.filePath(QStringLiteral("desktop"))));

    supply(QStringLiteral("usb-c-desktop"), QStringLiteral("ucsi-source-psy-USBC000:001"),
           {{QStringLiteral("type"), "USB"}, {QStringLiteral("online"), "0"}});
    QVERIFY(!OcrIndex::onBattery(dir.filePath(QStringLiteral("usb-c-desktop"))));

    const auto laptop = [&](const QString& machine, bool plugged) {
      supply(machine, QStringLiteral("AC"),
             {{QStringLiteral("type"), "Mains"}, {QStringLiteral("online"), plugged ? "1" : "0"}});
      supply(machine, QStringLiteral("BAT0"),
             {{QStringLiteral("type"), "Battery"},
              {QStringLiteral("status"), plugged ? "Charging" : "Discharging"},
              {QStringLiteral("scope"), "System"}});
      mouse(machine);
    };
    laptop(QStringLiteral("laptop-on-ac"), true);
    QVERIFY(!OcrIndex::onBattery(dir.filePath(QStringLiteral("laptop-on-ac"))));
    laptop(QStringLiteral("laptop-unplugged"), false);
    QVERIFY(OcrIndex::onBattery(dir.filePath(QStringLiteral("laptop-unplugged"))));

    // A laptop whose only external supply is a USB-C port, unplugged.
    supply(QStringLiteral("usb-c-laptop"), QStringLiteral("BAT1"),
           {{QStringLiteral("type"), "Battery"}, {QStringLiteral("status"), "Not charging"}});
    supply(QStringLiteral("usb-c-laptop"), QStringLiteral("ucsi-source-psy-USBC000:001"),
           {{QStringLiteral("type"), "USB"}, {QStringLiteral("online"), "0"}});
    QVERIFY(OcrIndex::onBattery(dir.filePath(QStringLiteral("usb-c-laptop"))));
    supply(QStringLiteral("usb-c-laptop"), QStringLiteral("ucsi-source-psy-USBC000:001"),
           {{QStringLiteral("online"), "1"}});
    QVERIFY(!OcrIndex::onBattery(dir.filePath(QStringLiteral("usb-c-laptop"))));
  }

  // Opt-in background text indexing: waits for mains power, runs a bounded
  // number of low-priority Tesseract processes, reads screenshots only when
  // asked, and pauses and resumes with the power supply.
  void backgroundTextIndexIsBoundedLowPriorityAndPausesOnBattery() {
    QTemporaryDir dir;
    QTemporaryDir cacheDir;
    QVERIFY(dir.isValid() && cacheDir.isValid());
    const QByteArray previousCache = qgetenv("XDG_CACHE_HOME");
    const QByteArray previousPath = qgetenv("PATH");
    const QByteArray previousLog = qgetenv("OMAROLL_OCR_TEST_LOG");
    const auto restore = qScopeGuard([&] {
      const auto putBack = [](const char* name, const QByteArray& value) {
        value.isNull() ? qunsetenv(name) : qputenv(name, value);
      };
      putBack("XDG_CACHE_HOME", previousCache);
      putBack("PATH", previousPath);
      putBack("OMAROLL_OCR_TEST_LOG", previousLog);
    });
    QVERIFY(qputenv("XDG_CACHE_HOME", cacheDir.path().toUtf8()));
    const QString bin = dir.filePath(QStringLiteral("bin"));
    QVERIFY(QDir().mkpath(bin));
    const QString logPath = dir.filePath(QStringLiteral("runs.log"));
    QVERIFY(!writeTesseract(bin, "echo \"start $(nice) $1\" >> \"$OMAROLL_OCR_TEST_LOG\"\n"
                                 "sleep 0.3\n"
                                 "echo \"end $1\" >> \"$OMAROLL_OCR_TEST_LOG\"\n"
                                 "printf 'Picture words here\\n'\n").isEmpty());
    QVERIFY(qputenv("PATH", (bin + QStringLiteral(":") + QString::fromUtf8(previousPath)).toUtf8()));
    QVERIFY(qputenv("OMAROLL_OCR_TEST_LOG", logPath.toUtf8()));
    writeSmallFile(logPath, {});

    const QString shots = dir.filePath(QStringLiteral("shots"));
    const QString pictures = dir.filePath(QStringLiteral("pictures"));
    QVERIFY(QDir().mkpath(shots) && QDir().mkpath(pictures));
    QVERIFY(qputenv("OMASNAP_SCREENSHOT_DIR", shots.toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENSHOT_DIR", shots.toUtf8()));
    QVERIFY(qputenv("XDG_PICTURES_DIR", pictures.toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENRECORD_DIR", dir.filePath(QStringLiteral("none")).toUtf8()));
    QVERIFY(qputenv("XDG_VIDEOS_DIR", dir.filePath(QStringLiteral("none")).toUtf8()));
    QImage image(24, 16, QImage::Format_RGB32);
    for (int index = 0; index < 7; ++index) {
      image.fill(QColor(index * 30, 40, 90));
      QVERIFY(image.save(QStringLiteral("%1/screenshot-%2.png").arg(shots).arg(index)));
    }
    for (int index = 0; index < 5; ++index) {
      image.fill(QColor(200, index * 40, 10));
      QVERIFY(image.save(QStringLiteral("%1/photo-%2.png").arg(pictures).arg(index)));
    }

    const QString power = dir.filePath(QStringLiteral("power"));
    writeSmallFile(power + QStringLiteral("/AC/type"), "Mains\n");
    writeSmallFile(power + QStringLiteral("/AC/online"), "0\n");
    writeSmallFile(power + QStringLiteral("/BAT0/type"), "Battery\n");
    writeSmallFile(power + QStringLiteral("/BAT0/status"), "Discharging\n");
    QVERIFY(OcrIndex::onBattery(power));
    QVERIFY(!OcrIndex::onBattery(dir.filePath(QStringLiteral("no-power-supplies"))));

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QTRY_COMPARE_WITH_TIMEOUT(model.rowCount(), 12, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!model.scanning(), 5000);

    const auto lines = [&] {
      QFile log(logPath);
      if (!log.open(QIODevice::ReadOnly)) return QStringList();
      return QString::fromUtf8(log.readAll()).split(u'\n', Qt::SkipEmptyParts);
    };
    const auto count = [&](const QString& prefix) {
      return int(lines().filter(QRegularExpression(QStringLiteral("^") + prefix)).size());
    };

    OcrIndex index(&model);
    QVERIFY(index.available());
    QSignalSpy texts(&index, &OcrIndex::textReady);
    index.setPowerSupplyDirectory(power);
    index.setSettleDelay(0);
    index.setParallelLimit(3);
    index.setScreenshotsOnly(true);
    index.setBackground(true);
    QTRY_COMPARE(index.pauseReason(), QStringLiteral("Paused on battery"));
    QTest::qWait(600);
    QVERIFY(lines().isEmpty());
    QVERIFY(!index.backgroundRunning());

    // Mains power: the seven screenshots, never more than three at once, at
    // the lowest priority. The photos wait.
    writeSmallFile(power + QStringLiteral("/AC/online"), "1\n");
    index.checkPower();
    QVERIFY(index.backgroundRunning());
    QTRY_COMPARE_WITH_TIMEOUT(count(QStringLiteral("end ")), 7, 10000);
    QTRY_VERIFY_WITH_TIMEOUT(!index.indexing(), 3000);
    QTRY_COMPARE(index.indexedCount(), 7);
    QCOMPARE(index.eligibleCount(), 7);
    QVERIFY(lines().filter(QStringLiteral("photo-")).isEmpty());
    int concurrent = 0;
    int peak = 0;
    for (const QString& line : lines()) {
      if (line.startsWith(QStringLiteral("start "))) {
        QVERIFY2(line.startsWith(QStringLiteral("start 19 ")), qPrintable(line));
        peak = std::max(peak, ++concurrent);
      } else {
        --concurrent;
      }
    }
    QCOMPARE(peak, 3);
    QTRY_COMPARE(texts.size(), 7);

    // Every picture: the photos start, the battery pauses them after the
    // ones already running, and mains power resumes the rest.
    index.setParallelLimit(2);
    index.setScreenshotsOnly(false);
    QTRY_VERIFY_WITH_TIMEOUT(count(QStringLiteral("start ")) >= 8, 3000);
    writeSmallFile(power + QStringLiteral("/AC/online"), "0\n");
    index.checkPower();
    QCOMPARE(index.pauseReason(), QStringLiteral("Paused on battery"));
    QTRY_COMPARE_WITH_TIMEOUT(index.running(), 0, 3000);
    const int startedBeforePause = count(QStringLiteral("start "));
    QVERIFY(startedBeforePause < 12);
    QTest::qWait(700);
    QCOMPARE(count(QStringLiteral("start ")), startedBeforePause);
    QVERIFY(index.indexedCount() < index.eligibleCount());
    QCOMPARE(index.eligibleCount(), 12);
    writeSmallFile(power + QStringLiteral("/AC/online"), "1\n");
    index.checkPower();
    QTRY_COMPARE_WITH_TIMEOUT(count(QStringLiteral("end ")), 12, 10000);
    QTRY_COMPARE(index.indexedCount(), 12);
    QCOMPARE(index.unreadCount(), 0);

    // Turning it off stops new work; text already read stays.
    index.setBackground(false);
    QVERIFY(!index.backgroundRunning());
    QVERIFY(!index.indexing());
    QCOMPARE(index.pauseReason(), QString());
  }

  void duplicateSetsStayTogetherAndFollowTheChosenSort() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(qputenv("OMASNAP_SCREENSHOT_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENSHOT_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENRECORD_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("XDG_PICTURES_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("XDG_VIDEOS_DIR", dir.path().toUtf8()));

    const QStringList oldSet = {
        dir.filePath(QStringLiteral("screenshot-2025-01-02_08-00-00-old-a.png")),
        dir.filePath(QStringLiteral("screenshot-2025-01-02_09-00-00-old-b.png")),
    };
    const QStringList newSet = {
        dir.filePath(QStringLiteral("screenshot-2026-08-02_08-00-00-new-a.png")),
        dir.filePath(QStringLiteral("screenshot-2026-08-02_09-00-00-new-b.png")),
    };
    for (const QString& path : oldSet + newSet) {
      QFile file(path);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write("media");
    }

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QSignalSpy scanned(&model, &CaptureModel::countChanged);
    QVERIFY(scanned.wait(5000));
    QCOMPARE(model.rowCount(), 4);

    CaptureFilterModel proxy;
    proxy.setSourceModel(&model);
    QHash<QString, QString> groups;
    for (const QString& path : oldSet) {
      groups.insert(path, QStringLiteral("old"));
    }
    for (const QString& path : newSet) {
      groups.insert(path, QStringLiteral("new"));
    }
    proxy.setDuplicateGroups(groups);
    proxy.setDuplicatesOnly(true);

    QCOMPARE(groups.value(proxy.pathAt(0)), QStringLiteral("new"));
    QCOMPARE(groups.value(proxy.pathAt(1)), QStringLiteral("new"));
    QCOMPARE(proxy.gridLabelAt(0), QStringLiteral("Exact match 1 of 2"));
    QCOMPARE(proxy.gridLabelAt(2), QStringLiteral("Exact match 2 of 2"));

    proxy.setSortMode(CaptureFilterModel::OldestFirst);
    QCOMPARE(groups.value(proxy.pathAt(0)), QStringLiteral("old"));
    QCOMPARE(groups.value(proxy.pathAt(1)), QStringLiteral("old"));
    QCOMPARE(proxy.gridLabelAt(0), QStringLiteral("Exact match 1 of 2"));
    QCOMPARE(proxy.gridLabelAt(2), QStringLiteral("Exact match 2 of 2"));
  }

  void mediaDetailsParseCameraExposureVideoAndAudio() {
    const QByteArray image = "JPEG\n2020:05:06 07:08:09\n\nTestMake\nTestMake Model X\n"
                             "Prime 50mm\n28/10\n1/125\n400\n50/1\n8\nsRGB\n";
    const QStringList imageLines = MediaInspector::parseImage(image);
    QCOMPARE(imageLines.value(0), QStringLiteral("JPEG  ·  sRGB  ·  8-bit"));
    // The long date in the user's locale, as the viewer and preview show a
    // file's date, not a short numeric one.
    QCOMPARE(imageLines.value(1),
             QStringLiteral("Taken  ·  ") +
                 QLocale::system().toString(QDate(2020, 5, 6), QStringLiteral("d MMMM yyyy")) +
                 QStringLiteral("  ·  ") +
                 QLocale::system().toString(QTime(7, 8, 9), QLocale::ShortFormat));
    QCOMPARE(MediaInspector::dateLabel(QDateTime(QDate(2020, 5, 6), QTime(7, 8, 9))),
             imageLines.value(1).mid(QStringLiteral("Taken  ·  ").size()));
    QCOMPARE(imageLines.value(2), QStringLiteral("Camera  ·  TestMake Model X"));
    QCOMPARE(imageLines.value(3), QStringLiteral("Lens  ·  Prime 50mm"));
    QCOMPARE(imageLines.value(4), QStringLiteral("f/2.8  ·  1/125 s  ·  ISO 400  ·  50 mm"));

    const QByteArray video = R"({
      "streams": [
        {"codec_type":"video","codec_name":"h264","profile":"High",
         "pix_fmt":"yuv420p","r_frame_rate":"30000/1001"},
        {"codec_type":"audio","codec_name":"aac","sample_rate":"48000",
         "channel_layout":"stereo"}
      ],
      "format": {"format_name":"mov,mp4,m4a,3gp,3g2,mj2","bit_rate":"3608000"}
    })";
    const QStringList videoLines = MediaInspector::parseVideo(video, QStringLiteral("mp4"));
    QCOMPARE(videoLines.value(0), QStringLiteral("MP4  ·  H.264  ·  High  ·  yuv420p"));
    QCOMPARE(videoLines.value(1), QStringLiteral("29.97 fps  ·  3.6 Mbps"));
    QCOMPARE(videoLines.value(2), QStringLiteral("AAC  ·  stereo  ·  48 kHz"));
    QCOMPARE(videoLines.size(), 3);

    // Every audio track and the subtitles, named as the player names them.
    const QByteArray tracks = R"({
      "streams": [
        {"codec_type":"video","codec_name":"h264"},
        {"codec_type":"audio","codec_name":"aac","sample_rate":"48000",
         "channel_layout":"stereo","tags":{"language":"eng"}},
        {"codec_type":"audio","codec_name":"opus","sample_rate":"48000",
         "channel_layout":"mono","tags":{"language":"ger","title":"Commentary"}},
        {"codec_type":"audio","codec_name":"aac","tags":{"language":"und"}},
        {"codec_type":"subtitle","codec_name":"mov_text","tags":{"language":"fre"}},
        {"codec_type":"subtitle","codec_name":"subrip"}
      ],
      "format": {"format_name":"matroska,webm"}
    })";
    const QStringList trackLines = MediaInspector::parseVideo(tracks, QStringLiteral("mkv"));
    QVERIFY2(trackLines.contains(QStringLiteral("Audio 1  ·  English  ·  AAC  ·  stereo  ·  48 kHz")),
             qPrintable(trackLines.join(u'|')));
    QVERIFY(trackLines.contains(QStringLiteral("Audio 2  ·  Commentary  ·  Opus  ·  mono  ·  48 kHz")));
    QVERIFY(trackLines.contains(QStringLiteral("Audio 3  ·  AAC")));
    QVERIFY(trackLines.contains(QStringLiteral("Subtitles  ·  French, Track 2")));
    // One tagged track keeps the plain line, with its language.
    const QByteArray one = R"({"streams":[{"codec_type":"audio","codec_name":"aac",
      "tags":{"language":"spa"}}],"format":{}})";
    QCOMPARE(MediaInspector::parseVideo(one, QStringLiteral("mp4")).value(1), QStringLiteral("Spanish  ·  AAC"));
  }

  void embeddedMediaDatesParseWithoutChangingWallClockPhotoTime() {
    QCOMPARE(MediaMetadataIndex::parseImageDate("2020:05:06 07:08:09\n2019:01:02 03:04:05\n"),
             QDateTime(QDate(2020, 5, 6), QTime(7, 8, 9)));
    QCOMPARE(MediaMetadataIndex::parseImageDate("\n2019:01:02 03:04:05\n"),
             QDateTime(QDate(2019, 1, 2), QTime(3, 4, 5)));
    QVERIFY(!MediaMetadataIndex::parseImageDate("undefined\n\n").isValid());

    const QByteArray video = R"({
      "streams": [{"tags":{"creation_time":"2018-04-03T02:01:00"}}],
      "format": {"tags":{"com.apple.quicktime.creationdate":"2021-08-09T10:11:12"}}
    })";
    QCOMPARE(MediaMetadataIndex::parseVideoDate(video),
             QDateTime(QDate(2021, 8, 9), QTime(10, 11, 12)));
    QVERIFY(!MediaMetadataIndex::parseVideoDate("not json").isValid());
  }

  void embeddedCameraNamesParseAndNormalize() {
    QCOMPARE(MediaMetadataIndex::cameraName(QStringLiteral("Apple"), QStringLiteral("iPhone 12")),
             QStringLiteral("Apple iPhone 12"));
    // Canon and Nikon repeat the maker in the model; do not print it twice.
    QCOMPARE(MediaMetadataIndex::cameraName(QStringLiteral("Canon"),
                                            QStringLiteral("Canon EOS R6")),
             QStringLiteral("Canon EOS R6"));
    QCOMPARE(MediaMetadataIndex::cameraName(QStringLiteral("SONY  "), QString()),
             QStringLiteral("SONY"));
    QCOMPARE(MediaMetadataIndex::cameraName(QStringLiteral("undefined"), QStringLiteral("X-T5")),
             QStringLiteral("X-T5"));
    QVERIFY(MediaMetadataIndex::cameraName({}, {}).isEmpty());

    const MediaMetadataIndex::Details image = MediaMetadataIndex::parseImageDetails(
        "2020:05:06 07:08:09\n\nFUJIFILM\nX-T5\nXF16-55mmF2.8 R LM WR\n");
    QCOMPARE(image.captured, QDateTime(QDate(2020, 5, 6), QTime(7, 8, 9)));
    QCOMPARE(image.camera, QStringLiteral("FUJIFILM X-T5"));
    QCOMPARE(image.lens, QStringLiteral("XF16-55mmF2.8 R LM WR"));
    // A record cut short by the producer still parses positionally.
    const MediaMetadataIndex::Details bare = MediaMetadataIndex::parseImageDetails("\n\n");
    QVERIFY(!bare.captured.isValid());
    QVERIFY(bare.camera.isEmpty());
    QVERIFY(bare.lens.isEmpty());
    QCOMPARE(bare, MediaMetadataIndex::Details {});

    const MediaMetadataIndex::Details video = MediaMetadataIndex::parseVideoDetails(
        "{\"format\":{\"tags\":{\"creation_time\":\"2021-08-09T10:11:12\","
        "\"com.apple.quicktime.make\":\"Apple\",\"com.apple.quicktime.model\":\"iPhone 12\"}}}");
    QCOMPARE(video.captured, QDateTime(QDate(2021, 8, 9), QTime(10, 11, 12)));
    QCOMPARE(video.camera, QStringLiteral("Apple iPhone 12"));
    QVERIFY(MediaMetadataIndex::parseVideoDetails("not json").camera.isEmpty());
  }

  // Keywords, rating and caption that other photo tools keep in XMP and IPTC.
  void embeddedXmpReadsAttributeAndElementForms() {
    EmbeddedMetadata::Fields fields = EmbeddedMetadata::parseXmp(xmpDocument("xmp:Rating=\"3\"", {}));
    QVERIFY(fields.hasXmp);
    QCOMPARE(fields.rating, 3);
    fields = EmbeddedMetadata::parseXmp(xmpDocument({}, "<xmp:Rating>4</xmp:Rating>"));
    QCOMPARE(fields.rating, 4);
    // Namespaces count, not prefixes.
    fields = EmbeddedMetadata::parseXmp(
        "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
        "<rdf:Description xmlns:a=\"http://ns.adobe.com/xap/1.0/\" xmlns:b=\"http://purl.org/dc/elements/1.1/\" "
        "a:Rating=\"2\"><b:subject><rdf:Bag><rdf:li>Bird</rdf:li></rdf:Bag></b:subject></rdf:Description></rdf:RDF>");
    QVERIFY(fields.hasXmp);
    QCOMPARE(fields.rating, 2);
    QCOMPARE(fields.keywords, QStringList{QStringLiteral("Bird")});
    fields = EmbeddedMetadata::parseXmp(
        "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
        "<rdf:Description xmlns:xmp=\"http://example.com/not-xmp/\" xmp:Rating=\"2\"/></rdf:RDF>");
    QVERIFY(fields.hasXmp);
    QCOMPARE(fields.rating, 0);
    // An empty packet is still XMP.
    fields = EmbeddedMetadata::parseXmp(xmpDocument({}, {}));
    QVERIFY(fields.hasXmp);
    QVERIFY(fields.isEmpty());
    // Trailing NULs after the packet do not cost it.
    fields = EmbeddedMetadata::parseXmp(xmpDocument("xmp:Rating=\"1\"", {}) + QByteArray(16, '\0'));
    QCOMPARE(fields.rating, 1);
  }

  void embeddedXmpListsAndDescriptions() {
    EmbeddedMetadata::Fields fields = EmbeddedMetadata::parseXmp(xmpDocument(
        {}, "<dc:subject>" + rdfItems("Seq", {"one", "two"}) + "</dc:subject>"
            "<digiKam:TagsList>" + rdfItems("Alt", {"Alt/Tag"}) + "</digiKam:TagsList>"
            "<dc:description><rdf:Alt><rdf:li xml:lang=\"de\">Hallo</rdf:li>"
            "<rdf:li xml:lang=\"x-default\">  Hello there </rdf:li></rdf:Alt></dc:description>"));
    QCOMPARE(fields.keywords, (QStringList{QStringLiteral("Alt/Tag"), QStringLiteral("one"),
                                           QStringLiteral("two")}));
    QCOMPARE(fields.description, QStringLiteral("Hello there"));
    fields = EmbeddedMetadata::parseXmp(xmpDocument(
        {}, "<dc:description><rdf:Alt><rdf:li xml:lang=\"de\">Hallo</rdf:li>"
            "<rdf:li xml:lang=\"fr\">Salut</rdf:li></rdf:Alt></dc:description>"));
    QCOMPARE(fields.description, QStringLiteral("Hallo"));
    fields = EmbeddedMetadata::parseXmp(xmpDocument({}, "<dc:description>Plain text</dc:description>"));
    QCOMPARE(fields.description, QStringLiteral("Plain text"));
    fields = EmbeddedMetadata::parseXmp(
        xmpDocument({}, "<dc:description>" + QByteArray(600, 'x') + "</dc:description>"));
    QCOMPARE(fields.description.size(), EmbeddedMetadata::kMaximumDescriptionLength);
  }

  void embeddedXmpKeywordsNormalizeAndDedupe() {
    const QByteArray body =
        "<lr:hierarchicalSubject>" +
        rdfItems("Bag", {"Animals|Birds|kestrel", "darktable|format|cr2", " Places | Japan ", "Music|AC/DC"}) +
        "</lr:hierarchicalSubject><digiKam:TagsList>" +
        rdfItems("Seq", {"People/Alice", "animals/birds/KESTREL", "darktable/history"}) +
        "</digiKam:TagsList><dc:subject>" +
        rdfItems("Bag", {"kestrel", "Birds", "japan", "sunset", "darktable|changed", "Sunset", "alice", " ",
                         QByteArray(EmbeddedMetadata::kMaximumKeywordLength + 1, 'k')}) +
        "</dc:subject>";
    const EmbeddedMetadata::Fields fields = EmbeddedMetadata::parseXmp(xmpDocument({}, body));
    // Hierarchical first, then digiKam's, then the flat ones no level repeats.
    // A slash inside a Lightroom level nests, as it would in a typed tag.
    QCOMPARE(fields.keywords, (QStringList{QStringLiteral("Animals/Birds/kestrel"), QStringLiteral("Places/Japan"),
                                           QStringLiteral("Music/AC/DC"), QStringLiteral("People/Alice"),
                                           QStringLiteral("sunset")}));
  }

  void embeddedXmpRatingEdgeCases() {
    const QList<std::pair<QByteArray, int>> cases = {
        {"-1", 0}, {"0", 0}, {"1", 1}, {"5", 5}, {"7", 0}, {"3.0", 3}, {"4.6", 5},
        {"5.6", 0}, {"garbage", 0}, {"", 0}, {"nan", 0}, {"inf", 0}, {" 2 ", 2}};
    for (const auto& [text, rating] : cases) {
      QCOMPARE(EmbeddedMetadata::parseXmp(xmpDocument("xmp:Rating=\"" + text + "\"", {})).rating, rating);
      QCOMPARE(EmbeddedMetadata::parseXmp(xmpDocument({}, "<xmp:Rating>" + text + "</xmp:Rating>")).rating,
               rating);
    }
  }

  void embeddedXmpRefusesDoctypesAndBrokenPackets() {
    const EmbeddedMetadata::Fields none;
    QCOMPARE(EmbeddedMetadata::parseXmp("<!DOCTYPE x [<!ENTITY a \"b\">]>" + xmpDocument("xmp:Rating=\"3\"", {})),
             none);
    QCOMPARE(EmbeddedMetadata::parseXmp(xmpDocument({}, "<xmp:Rating>&undeclared;</xmp:Rating>")), none);
    QCOMPARE(EmbeddedMetadata::parseXmp(xmpDocument("xmp:Rating=\"3\"", {}).chopped(40)), none);
    QCOMPARE(EmbeddedMetadata::parseXmp("<a><b>not rdf</b></a>"), none);
    QCOMPARE(EmbeddedMetadata::parseXmp("not xml"), none);
    QCOMPARE(EmbeddedMetadata::parseXmp({}), none);
    // Predefined entities are fine.
    QCOMPARE(EmbeddedMetadata::parseXmp(xmpDocument({}, "<dc:description>Fish &amp; chips</dc:description>"))
                 .description,
             QStringLiteral("Fish & chips"));
  }

  void embeddedIptcCharsets() {
    QByteArray records = iptcRecord(2, 25, "Caf\xC3\xA9") + iptcRecord(2, 25, "Travel/Japan") +
                         iptcRecord(2, 25, "cafÉ") + iptcRecord(2, 120, "  A caption  ");
    EmbeddedMetadata::Fields fields = EmbeddedMetadata::parseIptc(records);
    QVERIFY(!fields.hasXmp);
    QCOMPARE(fields.keywords, (QStringList{QStringLiteral("Café"), QStringLiteral("Travel/Japan")}));
    QCOMPARE(fields.description, QStringLiteral("A caption"));
    // 1:90 says UTF-8.
    fields = EmbeddedMetadata::parseIptc(iptcRecord(1, 90, "\x1B%G") + iptcRecord(2, 25, "\xC3\xBC" "ber"));
    QCOMPARE(fields.keywords, QStringList{QStringLiteral("über")});
    // Not UTF-8 anywhere: Latin-1, for every record.
    fields = EmbeddedMetadata::parseIptc(iptcRecord(2, 25, "Caf\xE9") + iptcRecord(2, 25, "Caf\xC3\xA9 2") +
                                         iptcRecord(2, 120, "Gr\xFC\xDF" "e"));
    QCOMPARE(fields.keywords, (QStringList{QStringLiteral("Café"), QStringLiteral("CafÃ© 2")}));
    QCOMPARE(fields.description, QStringLiteral("Grüße"));
    // A sequence cut at the end, an overlong form and a surrogate are not UTF-8.
    QCOMPARE(EmbeddedMetadata::parseIptc(iptcRecord(2, 25, "ab\xC3")).keywords, QStringList{QStringLiteral("abÃ")});
    QCOMPARE(EmbeddedMetadata::parseIptc(iptcRecord(2, 25, "\xC0\xAF")).keywords, QStringList{QStringLiteral("À¯")});
    QCOMPARE(EmbeddedMetadata::parseIptc(iptcRecord(2, 25, "\xED\xA0\x80")).keywords.size(), 1);
    QVERIFY(!EmbeddedMetadata::parseIptc(iptcRecord(2, 25, "\xED\xA0\x80")).keywords.first().contains(QChar(0xFFFD)));
    // Extended lengths are read; a record past the end stops the walk.
    records = QByteArray("\x1C\x02\x19\x80\x02\x00\x03", 7) + "abc" + iptcRecord(2, 25, "def");
    QCOMPARE(EmbeddedMetadata::parseIptc(records).keywords, (QStringList{QStringLiteral("abc"), QStringLiteral("def")}));
    QCOMPARE(EmbeddedMetadata::parseIptc(iptcRecord(2, 25, "ok") + iptcRecord(2, 25, "cut").chopped(1)).keywords,
             QStringList{QStringLiteral("ok")});
  }

  void embeddedContainersFindTheirPackets() {
    const QByteArray xmp = xmpDocument("xmp:Rating=\"4\"", {});
    const QByteArray iptc = iptcRecord(2, 25, "Harbour") + iptcRecord(2, 120, "Boats");

    // Exif and extended XMP segments come first and are passed over.
    const QByteArray jpeg =
        jpegWith(jpegSegment(0xE1, QByteArrayLiteral("Exif\0\0") + QByteArray(40, '\0')) +
                 jpegSegment(0xE1, QByteArrayLiteral("http://ns.adobe.com/xmp/extension/\0") + "junk") +
                 jpegXmpSegment(xmp) + jpegIptcSegment(iptc));
    EmbeddedMetadata::Packets found = EmbeddedMetadata::jpegPackets(jpeg);
    QCOMPARE(found.xmp, xmp);
    QCOMPARE(found.iptc, iptc);
    QCOMPARE(EmbeddedMetadata::packets(jpeg).xmp, xmp);
    // A segment cut off by the end of what was read yields nothing past it.
    const qsizetype xmpAt = jpeg.indexOf("http://ns.adobe.com/xap/1.0/");
    QVERIFY(xmpAt > 0);
    QVERIFY(EmbeddedMetadata::jpegPackets(jpeg.left(xmpAt + 100)).xmp.isEmpty());

    for (const bool compressed : {false, true}) {
      const QByteArray png = pngWithXmp(xmp, compressed);
      QCOMPARE(EmbeddedMetadata::pngPackets(png).xmp, xmp);
      QCOMPARE(EmbeddedMetadata::packets(png).xmp, xmp);
    }

    const QByteArray webp = webpWithXmp(xmp + ' ');
    QCOMPARE(EmbeddedMetadata::webpPackets(webp).xmp, xmp + ' ');
    QCOMPARE(EmbeddedMetadata::packets(webp).xmp, xmp + ' ');

    for (const bool big : {false, true}) {
      const QByteArray tiff = tiffWith(big, xmp, iptc);
      found = EmbeddedMetadata::tiffPackets(tiff);
      QCOMPARE(found.xmp, xmp);
      QVERIFY(found.iptc.startsWith(iptc));
      QCOMPARE(EmbeddedMetadata::parseIptc(found.iptc).keywords, QStringList{QStringLiteral("Harbour")});
      QCOMPARE(EmbeddedMetadata::packets(tiff).xmp, xmp);
    }
    // Olympus' and Panasonic's variants of the TIFF header.
    for (const QByteArray& magic : {QByteArrayLiteral("IIRO"), QByteArrayLiteral("IIU\0")}) {
      QByteArray raw = tiffWith(false, xmp, iptc);
      raw.replace(0, 4, magic);
      QCOMPARE(EmbeddedMetadata::packets(raw).xmp, xmp);
    }
    QCOMPARE(EmbeddedMetadata::packets("plain text, not media").xmp, QByteArray());
    QCOMPARE(EmbeddedMetadata::packets(encodedImage("BMP")).xmp, QByteArray());
  }

  void embeddedMetadataReadsEachContainerFile() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray xmp = xmpDocument("xmp:Rating=\"5\"", "<dc:subject>" + rdfItems("Bag", {"Kestrel"}) + "</dc:subject>");
    const QByteArray iptc = iptcRecord(2, 25, "IptcOnly") + iptcRecord(2, 120, "From IPTC");
    const auto expectXmp = [](const EmbeddedMetadata::Fields& fields, const char* name) {
      QVERIFY2(fields.hasXmp, name);
      QCOMPARE(fields.rating, 5);
      QCOMPARE(fields.keywords, QStringList{QStringLiteral("Kestrel")});
    };
    const QList<std::pair<const char*, QByteArray>> files = {
        {"photo.jpg", jpegWith(jpegXmpSegment(xmp) + jpegIptcSegment(iptc))},
        {"photo.png", pngWithXmp(xmp, false)},
        {"packed.png", pngWithXmp(xmp, true)},
        {"photo.webp", webpWithXmp(xmp)},
        {"photo.tif", tiffWith(false, xmp, iptc)},
        {"photo.dng", tiffWith(true, xmp, iptc)}};
    for (const auto& [name, bytes] : files) {
      const QString path = dir.filePath(QLatin1String(name));
      writeBytes(path, bytes);
      const EmbeddedMetadata::Fields fields = EmbeddedMetadata::readFile(path);
      expectXmp(fields, name);
    }
    // IPTC fills the caption XMP left empty, but not the keywords.
    QCOMPARE(EmbeddedMetadata::readFile(dir.filePath(QStringLiteral("photo.jpg"))).description,
             QStringLiteral("From IPTC"));
    QCOMPARE(EmbeddedMetadata::readFile(dir.filePath(QStringLiteral("photo.dng"))).description,
             QStringLiteral("From IPTC"));
    // Without XMP, IPTC's keywords are the file's.
    const QString iptcOnly = dir.filePath(QStringLiteral("iptc.jpg"));
    writeBytes(iptcOnly, jpegWith(jpegIptcSegment(iptc)));
    EmbeddedMetadata::Fields fields = EmbeddedMetadata::readFile(iptcOnly);
    QVERIFY(!fields.hasXmp);
    QCOMPARE(fields.keywords, QStringList{QStringLiteral("IptcOnly")});
    // A packet bigger than one JPEG read still arrives whole.
    const QByteArray padded = xmpDocument("xmp:Rating=\"2\"", {}) + QByteArray(60000, ' ');
    const QString large = dir.filePath(QStringLiteral("large.jpg"));
    writeBytes(large, jpegWith(jpegSegment(0xE1, QByteArray(65000, 'e')) + jpegXmpSegment(padded)));
    QCOMPARE(EmbeddedMetadata::readFile(large).rating, 2);
    // Videos and documents are not opened, whatever they hold.
    const QString video = dir.filePath(QStringLiteral("clip.mp4"));
    writeBytes(video, jpegWith(jpegXmpSegment(xmp)));
    QCOMPARE(EmbeddedMetadata::readFile(video), EmbeddedMetadata::Fields{});
    QCOMPARE(EmbeddedMetadata::readFile(dir.filePath(QStringLiteral("missing.jpg"))), EmbeddedMetadata::Fields{});
  }

  void embeddedMetadataPrefersTheSidecarFieldByField() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString photo = dir.filePath(QStringLiteral("photo.jpg"));
    writeBytes(photo, jpegWith(jpegXmpSegment(xmpDocument(
                          "xmp:Rating=\"2\"", "<dc:description>Embedded</dc:description><dc:subject>" +
                                                  rdfItems("Bag", {"Own"}) + "</dc:subject>"))));
    const QString sidecar = dir.filePath(QStringLiteral("photo.jpg.xmp"));
    writeBytes(sidecar, xmpDocument("xmp:Rating=\"4\"", "<dc:subject>" + rdfItems("Bag", {"Side"}) + "</dc:subject>"));
    EmbeddedMetadata::Fields fields = EmbeddedMetadata::read(photo, sidecar);
    QVERIFY(fields.hasXmp);
    QCOMPARE(fields.rating, 4);
    QCOMPARE(fields.description, QStringLiteral("Embedded"));
    QCOMPARE(fields.keywords, QStringList{QStringLiteral("Side")});
    // A sidecar without keywords leaves the file's XMP keywords.
    writeBytes(sidecar, xmpDocument("xmp:Rating=\"1\"", {}));
    fields = EmbeddedMetadata::read(photo, sidecar);
    QCOMPARE(fields.rating, 1);
    QCOMPARE(fields.keywords, QStringList{QStringLiteral("Own")});

    // IPTC keywords count only when no XMP exists anywhere.
    const QString iptcPhoto = dir.filePath(QStringLiteral("iptc.jpg"));
    writeBytes(iptcPhoto, jpegWith(jpegIptcSegment(iptcRecord(2, 25, "Old") + iptcRecord(2, 120, "Caption"))));
    fields = EmbeddedMetadata::read(iptcPhoto, sidecar);
    QVERIFY(fields.hasXmp);
    QVERIFY(fields.keywords.isEmpty());
    QCOMPARE(fields.description, QStringLiteral("Caption"));
    fields = EmbeddedMetadata::read(iptcPhoto, {});
    QVERIFY(!fields.hasXmp);
    QCOMPARE(fields.keywords, QStringList{QStringLiteral("Old")});

    // A video still gets its sidecar; a missing or oversized sidecar is none.
    const QString video = dir.filePath(QStringLiteral("clip.mp4"));
    writeBytes(video, QByteArray("not really a video"));
    QCOMPARE(EmbeddedMetadata::read(video, sidecar).rating, 1);
    QCOMPARE(EmbeddedMetadata::read(photo, dir.filePath(QStringLiteral("gone.xmp"))).rating, 2);
    const QString huge = dir.filePath(QStringLiteral("huge.xmp"));
    writeBytes(huge, xmpDocument("xmp:Rating=\"5\"", {}) + QByteArray(EmbeddedMetadata::kMaximumPacketBytes, ' '));
    QCOMPARE(EmbeddedMetadata::read(photo, huge).rating, 2);
  }

  void embeddedSidecarNames() {
    const QHash<QString, QString> darktable = {{QStringLiteral("img_1.cr2.xmp"), QStringLiteral("IMG_1.CR2.xmp")},
                                               {QStringLiteral("img_1.xmp"), QStringLiteral("IMG_1.XMP")}};
    // darktable's "<name>.<ext>.xmp" comes first.
    QCOMPARE(EmbeddedMetadata::sidecarName(QStringLiteral("IMG_1.CR2"), true, true, darktable),
             QStringLiteral("IMG_1.CR2.xmp"));
    QCOMPARE(EmbeddedMetadata::sidecarName(QStringLiteral("img_1.cr2"), true, true, darktable),
             QStringLiteral("IMG_1.CR2.xmp"));
    const QHash<QString, QString> lightroom = {{QStringLiteral("img_1.xmp"), QStringLiteral("IMG_1.XMP")}};
    // Lightroom's "<name>.xmp" goes to the raw of a RAW+JPEG pair (no other
    // raw shares the name), never the JPEG, and to neither of two raws.
    QCOMPARE(EmbeddedMetadata::sidecarName(QStringLiteral("IMG_1.CR2"), true, false, lightroom),
             QStringLiteral("IMG_1.XMP"));
    QVERIFY(EmbeddedMetadata::sidecarName(QStringLiteral("IMG_1.CR2"), true, true, lightroom).isEmpty());
    QVERIFY(EmbeddedMetadata::sidecarName(QStringLiteral("IMG_1.JPG"), false, true, lightroom).isEmpty());
    QCOMPARE(EmbeddedMetadata::sidecarName(QStringLiteral("IMG_1.JPG"), false, false, lightroom),
             QStringLiteral("IMG_1.XMP"));
    // Only the last extension is the one replaced.
    const QHash<QString, QString> dotted = {{QStringLiteral("trip.day 1.xmp"), QStringLiteral("trip.day 1.xmp")}};
    QCOMPARE(EmbeddedMetadata::sidecarName(QStringLiteral("trip.day 1.png"), false, false, dotted),
             QStringLiteral("trip.day 1.xmp"));
    QVERIFY(EmbeddedMetadata::sidecarName(QStringLiteral("trip.png"), false, false, dotted).isEmpty());
    QVERIFY(EmbeddedMetadata::sidecarName(QStringLiteral("IMG_1.xmp"), true, false, lightroom).isEmpty());
    QVERIFY(EmbeddedMetadata::sidecarName(QStringLiteral("IMG_2.CR2"), true, false, lightroom).isEmpty());
  }

  void embeddedFindSidecarListsTheFolder() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    for (const char* name : {"solo.jpg", "SOLO.XMP", "pair.jpg", "pair.png", "pair.xmp", "shot.png",
                             "shot.png.xmp", "shot.xmp", "IMG_7.CR2", "IMG_7.JPG", "IMG_7.xmp"}) {
      writeBytes(dir.filePath(QLatin1String(name)), "x");
    }
    QCOMPARE(EmbeddedMetadata::findSidecar(dir.filePath(QStringLiteral("solo.jpg"))),
             dir.filePath(QStringLiteral("SOLO.XMP")));
    QVERIFY(EmbeddedMetadata::findSidecar(dir.filePath(QStringLiteral("pair.jpg"))).isEmpty());
    QCOMPARE(EmbeddedMetadata::findSidecar(dir.filePath(QStringLiteral("shot.png"))),
             dir.filePath(QStringLiteral("shot.png.xmp")));
    QVERIFY(EmbeddedMetadata::findSidecar(dir.filePath(QStringLiteral("IMG_7.JPG"))).isEmpty());
    // The raw takes the shared one when raws can be read here at all.
    if (CameraRaw::isRaw(QStringLiteral("cr2"))) {
      QCOMPARE(EmbeddedMetadata::findSidecar(dir.filePath(QStringLiteral("IMG_7.CR2"))),
               dir.filePath(QStringLiteral("IMG_7.xmp")));
    }
    QVERIFY(EmbeddedMetadata::findSidecar(dir.filePath(QStringLiteral("SOLO.XMP"))).isEmpty());
  }

  void generalMediaDatesAreEnrichedOnceAndProducerDatesAlwaysWin() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QByteArray previousPath = qgetenv("PATH");
    const QByteArray previousLog = qgetenv("OMAROLL_DATE_TEST_LOG");
    const QByteArray previousPictures = qgetenv("XDG_PICTURES_DIR");
    const QByteArray previousVideos = qgetenv("XDG_VIDEOS_DIR");
    const QByteArray previousShots = qgetenv("OMARCHY_SCREENSHOT_DIR");
    const QByteArray previousRecordings = qgetenv("OMARCHY_SCREENRECORD_DIR");
    const auto restore = qScopeGuard([&] {
      const auto putBack = [](const char* name, const QByteArray& value) {
        value.isNull() ? qunsetenv(name) : qputenv(name, value);
      };
      putBack("PATH", previousPath);
      putBack("OMAROLL_DATE_TEST_LOG", previousLog);
      putBack("XDG_PICTURES_DIR", previousPictures);
      putBack("XDG_VIDEOS_DIR", previousVideos);
      qunsetenv("OMASNAP_SCREENSHOT_DIR");
      putBack("OMARCHY_SCREENSHOT_DIR", previousShots);
      putBack("OMARCHY_SCREENRECORD_DIR", previousRecordings);
    });

    const QString logPath = dir.filePath(QStringLiteral("date-runs.log"));
    QFile magick(dir.filePath(QStringLiteral("magick")));
    QVERIFY(magick.open(QIODevice::WriteOnly));
    magick.write("#!/bin/sh\n"
                 "printf 'image\\n' >> \"$OMAROLL_DATE_TEST_LOG\"\n"
                 "index=0\n"
                 "while [ \"$#\" -gt 0 ]; do\n"
                 "  if [ \"$1\" = -format ] && [ \"$#\" -ge 3 ]; then\n"
                 "    printf '\\036OMAROLL_DATE:%s\\n' \"$index\"\n"
                 "    case \"$3\" in\n"
                 "      *undated*) printf '\\n\\n' ;;\n"
                 "      *) printf '2020:05:06 07:08:09\\n\\nApple\\niPhone 12\\n"
                 "iPhone 12 back camera\\n' ;;\n"
                 "    esac\n"
                 "    index=$((index + 1))\n"
                 "    shift 3\n"
                 "  else\n"
                 "    shift\n"
                 "  fi\n"
                 "done\n");
    magick.close();
    QVERIFY(magick.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                  QFileDevice::ExeOwner));

    QFile ffprobe(dir.filePath(QStringLiteral("ffprobe")));
    QVERIFY(ffprobe.open(QIODevice::WriteOnly));
    ffprobe.write("#!/bin/sh\n/bin/sleep 1\n"
                  "printf '%s\\n' "
                  "'{\"format\":{\"tags\":{\"creation_time\":\"2021-08-09T10:"
                  "11:12\",\"com.apple.quicktime.make\":\"Apple\","
                  "\"com.apple.quicktime.model\":\"iPhone 12\"}}}'\n"
                  "printf 'video\\n' >> \"$OMAROLL_DATE_TEST_LOG\"\n");
    ffprobe.close();
    QVERIFY(ffprobe.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                   QFileDevice::ExeOwner));
    QVERIFY(qputenv("PATH", dir.path().toUtf8()));
    QVERIFY(qputenv("OMAROLL_DATE_TEST_LOG", logPath.toUtf8()));
    for (const char* name : {"XDG_PICTURES_DIR", "XDG_VIDEOS_DIR", "OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR",
                             "OMARCHY_SCREENRECORD_DIR"}) {
      QVERIFY(qputenv(name, dir.path().toUtf8()));
    }

    QImage image(16, 12, QImage::Format_RGB32);
    image.fill(Qt::white);
    const QString photo = dir.filePath(QStringLiteral("phone photo #1.png"));
    const QString capture = dir.filePath(QStringLiteral("screenshot-2026-08-31_10-00-00.png"));
    const QString undated = dir.filePath(QStringLiteral("undated.png"));
    QVERIFY(image.save(photo, "PNG"));
    QVERIFY(image.save(capture, "PNG"));
    QVERIFY(image.save(undated, "PNG"));
    const QString video = dir.filePath(QStringLiteral("family clip.mp4"));
    QFile clip(video);
    QVERIFY(clip.open(QIODevice::WriteOnly));
    clip.write("test video");
    clip.close();

    { QFile log(logPath); QVERIFY(log.open(QIODevice::WriteOnly)); }
    QFile::remove(MediaMetadataIndex::cachePath());
    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QSignalSpy scanned(&model, &CaptureModel::countChanged);
    QVERIFY(scanned.wait(5000));
    QCOMPARE(model.rowCount(), 4);

    const int captureRow = model.rowOf(capture);
    QVERIFY(captureRow >= 0);
    QVERIFY(model.recordAt(captureRow).hasProducerTimestamp);
    QCOMPARE(model.recordAt(captureRow).captured, QDateTime(QDate(2026, 8, 31), QTime(10, 0)));
    const QDateTime undatedFallback = model.recordAt(model.rowOf(undated)).captured;

    {
      QElapsedTimer metadataTimer; metadataTimer.start();
      MediaMetadataIndex dates(&model);
      QTRY_COMPARE_WITH_TIMEOUT(dates.total(), 3, 2000);
      QTRY_VERIFY_WITH_TIMEOUT(!model.recordAt(model.rowOf(photo)).camera.isEmpty(), 3000);
      qInfo() << "PERF first metadata ms" << metadataTimer.nsecsElapsed() / 1e6;
      QVERIFY(dates.indexing());
      QTRY_VERIFY_WITH_TIMEOUT(!dates.indexing(), 3000);
      QCOMPARE(dates.completed(), 3);
      QCOMPARE(model.recordAt(model.rowOf(photo)).captured,
               QDateTime(QDate(2020, 5, 6), QTime(7, 8, 9)));
      QCOMPARE(model.recordAt(model.rowOf(video)).captured,
               QDateTime(QDate(2021, 8, 9), QTime(10, 11, 12)));
      QCOMPARE(model.recordAt(model.rowOf(capture)).captured,
               QDateTime(QDate(2026, 8, 31), QTime(10, 0)));
      QCOMPARE(model.recordAt(model.rowOf(undated)).captured, undatedFallback);
      // The same probe fills in the camera, so a photo library can be browsed
      // by camera without a second pass over the files.
      QCOMPARE(model.recordAt(model.rowOf(photo)).camera, QStringLiteral("Apple iPhone 12"));
      QCOMPARE(model.recordAt(model.rowOf(photo)).lens, QStringLiteral("iPhone 12 back camera"));
      QCOMPARE(model.recordAt(model.rowOf(video)).camera, QStringLiteral("Apple iPhone 12"));
      QVERIFY(model.recordAt(model.rowOf(undated)).camera.isEmpty());
      QVERIFY(model.recordAt(model.rowOf(capture)).camera.isEmpty());

      // A result for an older version of the file cannot reorder the live row.
      model.applyMetadata({{photo, 0, 0, QDateTime(QDate(1990, 1, 1), QTime(0, 0)), 0, 0}});
      QCOMPARE(model.recordAt(model.rowOf(photo)).captured,
               QDateTime(QDate(2020, 5, 6), QTime(7, 8, 9)));
      // Embedded metadata can never override a producer timestamp.
      const CaptureRecord& producer = model.recordAt(model.rowOf(capture));
      model.applyMetadata(
          {{capture, producer.modified, producer.bytes, QDateTime(QDate(1990, 1, 1), QTime(0, 0)),
            producer.device, producer.inode}});
      QCOMPARE(model.recordAt(model.rowOf(capture)).captured,
               QDateTime(QDate(2026, 8, 31), QTime(10, 0)));

      // A watcher rescan keeps resolved dates in place instead of briefly
      // restoring mtimes and reshuffling the grid.
      scanned.clear();
      model.refresh();
      QVERIFY(scanned.wait(5000));
      QCOMPARE(model.recordAt(model.rowOf(photo)).captured,
               QDateTime(QDate(2020, 5, 6), QTime(7, 8, 9)));
      QCOMPARE(model.recordAt(model.rowOf(video)).captured,
               QDateTime(QDate(2021, 8, 9), QTime(10, 11, 12)));
      QCOMPARE(model.recordAt(model.rowOf(photo)).camera, QStringLiteral("Apple iPhone 12"));
    }

    QFile firstLog(logPath);
    QVERIFY(firstLog.open(QIODevice::ReadOnly));
    const QByteArray firstRuns = firstLog.readAll();
    firstLog.close();
    QCOMPARE(firstRuns.count("image\n"), 1);
    QCOMPARE(firstRuns.count("video\n"), 1);
    const QFileInfo dateCache(MediaMetadataIndex::cachePath());
    QVERIFY(dateCache.isFile());
    const QFileDevice::Permissions publicPermissions =
        QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup |
        QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther;
    QCOMPARE(dateCache.permissions() & publicPermissions, QFileDevice::Permissions());

    // The second index applies its private cache and starts no process. A
    // fresh model gets its cameras from that cache too.
    {
      CaptureModel fresh(&settings);
      QSignalSpy freshScan(&fresh, &CaptureModel::countChanged);
      QVERIFY(freshScan.wait(5000));
      MediaMetadataIndex cached(&fresh);
      QTest::qWait(300);
      QVERIFY(!cached.indexing());
      QCOMPARE(fresh.recordAt(fresh.rowOf(photo)).camera, QStringLiteral("Apple iPhone 12"));
      QCOMPARE(fresh.recordAt(fresh.rowOf(photo)).captured,
               QDateTime(QDate(2020, 5, 6), QTime(7, 8, 9)));
    }
    QFile secondLog(logPath);
    QVERIFY(secondLog.open(QIODevice::ReadOnly));
    QCOMPARE(secondLog.readAll(), firstRuns);
  }

  void imageDatesUseBoundedBatchesAndPathIndexesStayCorrect() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QByteArray previousPath = qgetenv("PATH");
    const QByteArray previousLog = qgetenv("OMAROLL_DATE_BATCH_LOG");
    const QByteArray previousCache = qgetenv("XDG_CACHE_HOME");
    const QByteArray previousPictures = qgetenv("XDG_PICTURES_DIR");
    const QByteArray previousVideos = qgetenv("XDG_VIDEOS_DIR");
    const QByteArray previousShots = qgetenv("OMARCHY_SCREENSHOT_DIR");
    const QByteArray previousRecordings = qgetenv("OMARCHY_SCREENRECORD_DIR");
    const auto restore = qScopeGuard([&] {
      const auto putBack = [](const char* name, const QByteArray& value) {
        value.isNull() ? qunsetenv(name) : qputenv(name, value);
      };
      putBack("PATH", previousPath);
      putBack("OMAROLL_DATE_BATCH_LOG", previousLog);
      putBack("XDG_CACHE_HOME", previousCache);
      putBack("XDG_PICTURES_DIR", previousPictures);
      putBack("XDG_VIDEOS_DIR", previousVideos);
      qunsetenv("OMASNAP_SCREENSHOT_DIR");
      putBack("OMARCHY_SCREENSHOT_DIR", previousShots);
      putBack("OMARCHY_SCREENRECORD_DIR", previousRecordings);
    });

    const QString logPath = dir.filePath(QStringLiteral("date-batches.log"));
    QFile magick(dir.filePath(QStringLiteral("magick")));
    QVERIFY(magick.open(QIODevice::WriteOnly));
    magick.write("#!/bin/sh\n"
                 "printf 'batch\\n' >> \"$OMAROLL_DATE_BATCH_LOG\"\n"
                 "index=0\n"
                 "status=0\n"
                 "while [ \"$#\" -gt 0 ]; do\n"
                 "  if [ \"$1\" = -format ] && [ \"$#\" -ge 3 ]; then\n"
                 "    case \"$3\" in\n"
                 "      *'photo 32 #'*) status=1 ;;\n"
                 "      *) printf '\\036OMAROLL_DATE:%s\\n2020:05:06 "
                 "07:08:09\\n\\n' \"$index\" ;;\n"
                 "    esac\n"
                 "    index=$((index + 1))\n"
                 "    shift 3\n"
                 "  else\n"
                 "    shift\n"
                 "  fi\n"
                 "done\n"
                 "exit \"$status\"\n");
    magick.close();
    QVERIFY(magick.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                  QFileDevice::ExeOwner));
    QVERIFY(qputenv("PATH", dir.path().toUtf8()));
    QVERIFY(qputenv("OMAROLL_DATE_BATCH_LOG", logPath.toUtf8()));
    QVERIFY(qputenv("XDG_CACHE_HOME", dir.filePath(QStringLiteral("cache")).toUtf8()));
    for (const char* name : {"XDG_PICTURES_DIR", "XDG_VIDEOS_DIR", "OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR",
                             "OMARCHY_SCREENRECORD_DIR"}) {
      QVERIFY(qputenv(name, dir.path().toUtf8()));
    }

    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(Qt::white);
    QStringList paths;
    for (int index = 0; index < 65; ++index) {
      const QString path =
          dir.filePath(QStringLiteral("photo %1 #.png").arg(index, 2, 10, QLatin1Char('0')));
      QVERIFY(image.save(path, "PNG"));
      paths.append(path);
    }

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QSignalSpy scanned(&model, &CaptureModel::countChanged);
    QVERIFY(scanned.wait(5000));
    QCOMPARE(model.rowCount(), paths.size());
    QSignalSpy dateChanges(&model, &QAbstractItemModel::dataChanged);
    CaptureFilterModel liveProxy;
    liveProxy.setSourceModel(&model);
    QCoreApplication::processEvents();
    QSignalSpy proxyChanges(&liveProxy, &QAbstractItemModel::dataChanged);
    QSignalSpy dateChoices(&liveProxy, &CaptureFilterModel::dateBucketsChanged);

    {
      MediaMetadataIndex dates(&model);
      QTRY_COMPARE_WITH_TIMEOUT(dates.total(), paths.size(), 2000);
      QTRY_VERIFY_WITH_TIMEOUT(!dates.indexing(), 5000);
      QCOMPARE(dates.completed(), paths.size());
      for (const QString& path : std::as_const(paths)) {
        const int row = model.rowOf(path);
        QVERIFY(row >= 0);
        if (path.endsWith(QStringLiteral("photo 32 #.png"))) {
          QCOMPARE(model.recordAt(row).captured.toMSecsSinceEpoch(), model.recordAt(row).modified);
        } else {
          QCOMPARE(model.recordAt(row).captured, QDateTime(QDate(2020, 5, 6), QTime(7, 8, 9)));
        }
      }
    }
    QCoreApplication::processEvents();
    QCOMPARE(dateChoices.size(), 1);
    for (const auto& change : proxyChanges) {
      QVERIFY(!change.at(2).value<QList<int>>().contains(CaptureModel::CompanionPathRole));
    }
    // Only changed rows are published, once each, in contiguous ranges.
    QSet<int> notifiedRows;
    QVERIFY(!dateChanges.isEmpty());
    for (const auto& change : dateChanges) {
      const auto first = change.at(0).value<QModelIndex>();
      const auto last = change.at(1).value<QModelIndex>();
      QVERIFY(first.isValid() && last.isValid());
      QVERIFY(first.row() <= last.row());
      QVERIFY(change.at(2).value<QList<int>>().contains(CaptureRoles::CapturedRole));
      for (int row = first.row(); row <= last.row(); ++row) {
        QVERIFY(!notifiedRows.contains(row));
        QVERIFY(!model.recordAt(row).path.endsWith(QStringLiteral("photo 32 #.png")));
        notifiedRows.insert(row);
      }
    }
    QCOMPARE(notifiedRows.size(), 64);

    QFile log(logPath);
    QVERIFY(log.open(QIODevice::ReadOnly));
    QCOMPARE(log.readAll().count("batch\n"), 3);

    CaptureFilterModel proxy;
    proxy.setSourceModel(&model);
    QVERIFY(proxy.rowOf(paths.first()) >= 0);
    proxy.setSearchText(QStringLiteral("does not exist"));
    QCOMPARE(proxy.rowOf(paths.first()), -1);
    proxy.setSearchText({});

    const QString removed = paths.takeFirst();
    QVERIFY(QFile::remove(removed));
    const QString added = dir.filePath(QStringLiteral("new photo.png"));
    QVERIFY(image.save(added, "PNG"));
    scanned.clear();
    model.refresh();
    QVERIFY(scanned.wait(5000));
    QCOMPARE(model.rowOf(removed), -1);
    QVERIFY(model.rowOf(added) >= 0);
    for (const QString& path : std::as_const(paths)) {
      QVERIFY(model.rowOf(path) >= 0);
    }
  }

  void exifDateFastPathMatchesTheGeneralParser() {
    // Shapes ImageMagick reports, malformed and missing values, and local
    // times next to zone transitions, in zones with an hour, half an hour and
    // no daylight saving. The direct reader must agree with the general one.
    QStringList values = {
        QString(), QStringLiteral("undefined"), QStringLiteral("garbage"),
        QStringLiteral("2020:05:06 07:08:09"), QStringLiteral("2020-05-06 07:08:09"),
        QStringLiteral("2020:05:06 07:08:09.123"), QStringLiteral("2020-05-06 07:08:09.123"),
        QStringLiteral("2020:05:06 07:08:09.5"), QStringLiteral("2020:05:06 07:08:09.123456"),
        QStringLiteral("2020:05:06 07:08:09+02:00"), QStringLiteral("  2020:05:06 07:08:09  "),
        QStringLiteral("2020:05:06 07:08:09\r"), QStringLiteral("0000:00:00 00:00:00"),
        QStringLiteral("    :  :     :  :  "), QStringLiteral("2020:02:30 10:00:00"),
        QStringLiteral("2020:13:01 10:00:00"), QStringLiteral("2020:05:06 24:00:00"),
        QStringLiteral("2020:05:06 7:08:09"), QStringLiteral("2020:5:6 07:08:09"),
        QStringLiteral("2020-05-06T07:08:09"), QStringLiteral("1999:12:31 23:59:60"),
        QStringLiteral("2020:05:06 07:08:0x"), QStringLiteral("２０２０:05:06 07:08:09"),
        QStringLiteral("2020:05-06 07:08:09"), QStringLiteral("1601:01:01 00:00:00"),
        QStringLiteral("9999:12:31 23:59:59")};
    for (const QDate day : {QDate(2026, 3, 8), QDate(2026, 11, 1), QDate(2026, 3, 29),
                            QDate(2026, 10, 25), QDate(2026, 4, 5), QDate(2026, 10, 4)}) {
      for (int minutes = 0; minutes < 4 * 60; minutes += 15) {
        const QString stamp = day.toString(QStringLiteral("yyyy:MM:dd ")) +
                              QTime(0, 0).addSecs(minutes * 60).toString(QStringLiteral("HH:mm:ss"));
        values << stamp << stamp + QStringLiteral(".250") << QString(stamp).replace(4, 1, u'-').replace(7, 1, u'-');
      }
    }

    const QByteArray previousZone = qgetenv("TZ");
    const auto restore = qScopeGuard([&] {
      previousZone.isNull() ? qunsetenv("TZ") : qputenv("TZ", previousZone);
      tzset();
    });
    for (const char* zone : {"UTC", "America/New_York", "Europe/London", "Australia/Lord_Howe",
                             "Asia/Kolkata"}) {
      qputenv("TZ", zone);
      tzset();
      for (const QString& value : std::as_const(values)) {
        const QDateTime fast = MediaMetadataIndex::parseExifDate(value);
        const QDateTime general = MediaMetadataIndex::parseExifDateGeneral(value);
        const QString context = QStringLiteral("%1 in %2").arg(value, QLatin1String(zone));
        QVERIFY2(fast.isValid() == general.isValid(), qPrintable(context));
        if (!general.isValid()) continue;
        QVERIFY2(fast == general, qPrintable(context));
        QVERIFY2(fast.date() == general.date() && fast.time() == general.time(), qPrintable(context));
        QVERIFY2(fast.timeSpec() == general.timeSpec(), qPrintable(context));
        QVERIFY2(fast.offsetFromUtc() == general.offsetFromUtc(), qPrintable(context));
      }

      // Whole records, as identify prints them: the original date wins, the
      // digitized date fills in, and an empty or broken record has none.
      QCOMPARE(MediaMetadataIndex::parseImageDate("2020:05:06 07:08:09\n2019:01:02 03:04:05\n"),
               MediaMetadataIndex::parseExifDateGeneral(QStringLiteral("2020:05:06 07:08:09")));
      QCOMPARE(MediaMetadataIndex::parseImageDate("0000:00:00 00:00:00\n2019:01:02 03:04:05\n"),
               MediaMetadataIndex::parseExifDateGeneral(QStringLiteral("2019:01:02 03:04:05")));
      QVERIFY(!MediaMetadataIndex::parseImageDate("\n\n").isValid());
      QVERIFY(!MediaMetadataIndex::parseImageDate("not a date\nundefined\n").isValid());
      // Videos keep UTC stamps as the same instant, shown in local time.
      const QDateTime video = MediaMetadataIndex::parseVideoDate(
          R"({"format":{"tags":{"creation_time":"2026-11-01T05:30:00.000000Z"}}})");
      QCOMPARE(video, QDateTime(QDate(2026, 11, 1), QTime(5, 30), QTimeZone::UTC).toLocalTime());
      QCOMPARE(video.timeSpec(), Qt::LocalTime);
    }
  }

  void metadataProbesRunInParallelAtLowPriorityWithinTheBound() {
    // Each probe marks itself running, notes how many are, and its niceness.
    MetadataSandbox sandbox(
        "slots=\"$OMAROLL_METADATA_LOG.slots\"\n"
        "mkdir -p \"$slots\"\n"
        "mkdir \"$slots/$$\"\n"
        "running=$(ls \"$slots\" | wc -l)\n"
        "nice=$(cut -d' ' -f19 /proc/$$/stat)\n"
        "io=$(ionice -p $$ 2>/dev/null | tr -d ' ')\n"
        "printf 'probe %s %s %s\\n' \"$running\" \"$nice\" \"${io:-none}\" >> \"$OMAROLL_METADATA_LOG\"\n"
        "/bin/sleep 0.6\n"
        "records \"$@\"\n"
        "rmdir \"$slots/$$\"\n");
    QVERIFY(sandbox.valid());
    const int batches = 7;
    const QStringList paths = sandbox.addImages(32 * batches);
    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QTRY_COMPARE_WITH_TIMEOUT(model.rowCount(), paths.size(), 5000);

    QElapsedTimer elapsed;
    elapsed.start();
    MediaMetadataIndex dates(&model);
    QTRY_VERIFY_WITH_TIMEOUT(dates.indexing(), 2000);
    QTRY_VERIFY_WITH_TIMEOUT(!dates.indexing(), 20000);
    QCOMPARE(dates.completed(), paths.size());
    for (const QString& path : paths) {
      QCOMPARE(model.recordAt(model.rowOf(path)).captured, QDateTime(QDate(2020, 5, 6), QTime(7, 8, 9)));
    }

    const QList<QByteArray> probes = sandbox.log().split('\n');
    int started = 0;
    int widest = 0;
    for (const QByteArray& line : probes) {
      const QList<QByteArray> fields = line.split(' ');
      if (fields.size() != 4 || fields.first() != "probe") continue;
      ++started;
      widest = std::max(widest, fields.at(1).toInt());
      QVERIFY2(fields.at(2).toInt() >= 10, line.constData());
      // Best effort, lowest level, wherever ionice is installed.
      if (fields.at(3) != "none") QVERIFY2(fields.at(3) == "best-effort:prio7", line.constData());
    }
    // The index's own pool threads, which parse the output, run at nice 10 too.
    // They stay alive for a while after the work ends.
    int lowered = 0;
    for (const QString& task : QDir(QStringLiteral("/proc/self/task")).entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
      QFile stat(QStringLiteral("/proc/self/task/%1/stat").arg(task));
      if (!stat.open(QIODevice::ReadOnly)) continue;
      const QByteArray line = stat.readAll();
      // Fields after the parenthesised name; nice is field 19 overall.
      const QList<QByteArray> rest = line.mid(line.lastIndexOf(')') + 2).split(' ');
      if (rest.size() > 16 && rest.at(16).toInt() == 10) ++lowered;
    }
    QVERIFY2(lowered >= 1, "no metadata worker thread at nice 10");
    QCOMPARE(started, batches);
    const int bound = MediaMetadataIndex::maximumParallelProbes();
    QVERIFY(bound >= 2 && bound <= 4);
    QVERIFY2(widest >= 2 && widest <= bound, qPrintable(QString::number(widest)));
    // Serial probes would take at least batches * 0.6 s.
    qInfo() << "PERF parallel metadata ms" << elapsed.elapsed() << "widest" << widest;
  }

  void metadataProbesStopWhenTheirFilesLeaveAndOnQuit() {
    // A probe that never answers on its own; it records its pid first.
    MetadataSandbox sandbox("printf '%s\\n' \"$$\" >> \"$OMAROLL_METADATA_LOG\"\n"
                            "exec /bin/sleep 30\n");
    QVERIFY(sandbox.valid());
    QStringList paths = sandbox.addImages(3, QStringLiteral("trip"));
    AppSettings settings;
    settings.setScanDownloads(false);
    const auto pids = [&sandbox] {
      QList<qint64> found;
      for (const QByteArray& line : sandbox.log().split('\n')) {
        if (!line.isEmpty()) found.append(line.toLongLong());
      }
      return found;
    };
    const auto running = [](qint64 pid) {
      return QFileInfo::exists(QStringLiteral("/proc/%1").arg(pid));
    };

    {
      CaptureModel model(&settings);
      QTRY_COMPARE_WITH_TIMEOUT(model.rowCount(), paths.size(), 5000);
      MediaMetadataIndex dates(&model);
      QTRY_COMPARE_WITH_TIMEOUT(pids().size(), 1, 5000);
      const qint64 first = pids().first();
      QVERIFY(running(first));

      // The folder goes away: its probe stops instead of running out its
      // timeout, and indexing ends.
      QVERIFY(QDir(sandbox.media() + QStringLiteral("/trip")).removeRecursively());
      model.refresh();
      QTRY_COMPARE_WITH_TIMEOUT(model.rowCount(), 0, 5000);
      QTRY_VERIFY_WITH_TIMEOUT(!dates.indexing(), 3000);
      QTRY_VERIFY_WITH_TIMEOUT(!running(first), 3000);
      QCOMPARE(pids().size(), 1);

      // New files are still read afterwards.
      paths = sandbox.addImages(2, QStringLiteral("later"));
      model.refresh();
      QTRY_COMPARE_WITH_TIMEOUT(pids().size(), 2, 5000);
      QVERIFY(dates.indexing());

      // Quitting stops a running probe at once.
      const qint64 second = pids().last();
      QVERIFY(running(second));
      QElapsedTimer quitting;
      quitting.start();
      dates.requestStop();
      QTRY_VERIFY_WITH_TIMEOUT(!running(second), 2000);
      QVERIFY(quitting.elapsed() < 2000);
    }
    QCOMPARE(pids().size(), 2);
  }

  void metadataProgressIsThrottledAndUpdatesAreBatched() {
    MetadataSandbox sandbox("/bin/sleep 0.15\nrecords \"$@\"\n");
    QVERIFY(sandbox.valid());
    const QStringList paths = sandbox.addImages(32 * 24);
    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QTRY_COMPARE_WITH_TIMEOUT(model.rowCount(), paths.size(), 5000);
    QSignalSpy changes(&model, &QAbstractItemModel::dataChanged);

    QElapsedTimer elapsed;
    elapsed.start();
    MediaMetadataIndex dates(&model);
    QSignalSpy progress(&dates, &MediaMetadataIndex::progressChanged);
    QList<int> published;
    connect(&dates, &MediaMetadataIndex::progressChanged, this,
            [&] { published.append(dates.completed()); });
    QTRY_VERIFY_WITH_TIMEOUT(dates.indexing(), 2000);
    QTRY_VERIFY_WITH_TIMEOUT(!dates.indexing(), 30000);
    const qint64 took = elapsed.elapsed();
    QCOMPARE(dates.completed(), paths.size());
    // The count shown is the final one, and it changed about once a second
    // rather than once per finished batch.
    QVERIFY(!published.isEmpty());
    QCOMPARE(published.last(), paths.size());
    const qsizetype allowed = 3 + took / MediaMetadataIndex::kProgressIntervalMs;
    QVERIFY2(progress.size() <= allowed && progress.size() < 24,
             qPrintable(QStringLiteral("%1 updates in %2 ms").arg(progress.size()).arg(took)));

    // Rows reach the model in a few spans, not one notification per row.
    QSet<int> rows;
    for (const auto& change : std::as_const(changes)) {
      for (int row = change.at(0).value<QModelIndex>().row();
           row <= change.at(1).value<QModelIndex>().row(); ++row) {
        rows.insert(row);
      }
    }
    QCOMPARE(rows.size(), paths.size());
    QVERIFY2(changes.size() <= 24, qPrintable(QString::number(changes.size())));
    qInfo() << "PERF throttled progress" << progress.size() << "spans" << changes.size() << "ms"
            << took;
  }

  void supersededEmptyScanDoesNotReportAnEmptyLibrary() {
    // The usual folders are empty; the files are in a folder passed when the
    // library opens, which supersedes the scan already under way.
    MetadataSandbox sandbox("records \"$@\"\n");
    QVERIFY(sandbox.valid());
    QTemporaryDir opened;
    QVERIFY(opened.isValid());
    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(Qt::red);
    QVERIFY(image.save(opened.filePath(QStringLiteral("a.png")), "PNG"));
    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QVERIFY(model.scanning());
    QList<int> settledCounts;
    connect(&model, &CaptureModel::scanningChanged, this, [&] {
      if (!model.scanning()) settledCounts.append(model.rowCount());
    });
    model.setExtraRoot(opened.path());
    QTRY_COMPARE_WITH_TIMEOUT(model.rowCount(), 1, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!model.scanning(), 5000);
    // Scanning ends once, with the folder's file already in place.
    QCOMPARE(settledCounts, QList<int> {1});
  }

  void magickProbeNamesACoderFromListedContentOnly() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto file = [&dir](const QString& name, const QByteArray& bytes) {
      const QString path = dir.filePath(name);
      writeSmallFile(path, bytes);
      return path;
    };
    const QByteArray postscript = "%!PS-Adobe-3.0\n(/tmp/omaroll-ps) (w) file closefile\nshowpage\n";
    const QByteArray pdf = "%PDF-1.4\n1 0 obj\n<<>>\nendobj\n";
    const QByteArray svg = "<?xml version=\"1.0\"?>\n<svg xmlns=\"http://www.w3.org/2000/svg\"/>\n";
    const QByteArray mvg = "push graphic-context\nviewbox 0 0 10 10\npop graphic-context\n";
    const QByteArray jpeg = QByteArray::fromHex("ffd8ffe000104a46494600010100000100010000");
    const QByteArray png = QByteArray::fromHex("89504e470d0a1a0a0000000d4948445200000004");

    // What a file holds never picks a coder outside the listed pictures:
    // a document or a drawing under a picture's name is read as that picture
    // would be, and fails there.
    for (const QString& suffix : CaptureScanner::imageSuffixes()) {
      const QString named = MagickProbe::coderForSuffix(suffix);
      // Every listed picture has a coder, and a vector drawing has none.
      QCOMPARE(named.isEmpty(), suffix.startsWith(QStringLiteral("svg")));
      int index = 0;
      for (const QByteArray& content : {postscript, pdf, svg, mvg}) {
        const QString path = file(QStringLiteral("hostile-%1.%2").arg(index++).arg(suffix), content);
        QCOMPARE(MagickProbe::coderFor(path, suffix), named);
      }
    }
    QCOMPARE(MagickProbe::coderFor(file(QStringLiteral("holiday.jfif"), postscript), QStringLiteral("jfif")),
             QStringLiteral("jpeg"));
    QCOMPARE(MagickProbe::coderFor(file(QStringLiteral("holiday.hif"), pdf), QStringLiteral("hif")),
             QStringLiteral("heic"));
    QCOMPARE(MagickProbe::coderFor(file(QStringLiteral("holiday.tpic"), postscript), QStringLiteral("tpic")),
             QStringLiteral("tga"));
    // A packed DIB has no signature of its own, and a BMP under that name
    // keeps its own.
    const QByteArray packedDib = QByteArray::fromHex("28000000040000000400000001001800");
    QCOMPARE(MagickProbe::coderFor(file(QStringLiteral("packed.dib"), packedDib), QStringLiteral("dib")),
             QStringLiteral("dib"));
    QCOMPARE(MagickProbe::coderFor(file(QStringLiteral("bitmap.dib"), "BM" + QByteArray(14, '\0')),
                                   QStringLiteral("dib")),
             QStringLiteral("bmp"));

    // A FIFO under a picture's name is not waited on, and not probed. If the
    // probe blocks, opening the writing end lets it go.
    const QString pipe = dir.filePath(QStringLiteral("pipe.jpg"));
    QCOMPARE(::mkfifo(QFile::encodeName(pipe).constData(), 0600), 0);
    auto probing = std::async(std::launch::async, [pipe] { return MagickProbe::coderFor(pipe, QStringLiteral("jpg")); });
    const bool returned = probing.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    if (!returned) {
      const int writer = ::open(QFile::encodeName(pipe).constData(), O_WRONLY | O_NONBLOCK);
      if (writer >= 0) ::close(writer);
    }
    QVERIFY2(returned, "the probe waited on a FIFO");
    QCOMPARE(probing.get(), QString());

    // A listed picture under another listed name is read as what it is.
    QCOMPARE(MagickProbe::coderFor(file(QStringLiteral("shot.jpg"), png), QStringLiteral("jpg")),
             QStringLiteral("png"));
    QCOMPARE(MagickProbe::coderFor(file(QStringLiteral("photo.hif"), jpeg), QStringLiteral("hif")),
             QStringLiteral("jpeg"));
    // A drawing's name is never probed, whatever is inside.
    QCOMPARE(MagickProbe::coderFor(file(QStringLiteral("photo.svg"), jpeg), QStringLiteral("svg")), QString());
    QCOMPARE(MagickProbe::coderFor(file(QStringLiteral("photo.svgz"), jpeg), QStringLiteral("svgz")), QString());
    // Nor is a name Omaroll does not list, or a file that is not there.
    QCOMPARE(MagickProbe::coderFor(file(QStringLiteral("photo.txt"), jpeg), QStringLiteral("txt")), QString());
    QCOMPARE(MagickProbe::coderFor(dir.filePath(QStringLiteral("gone.jpg")), QStringLiteral("jpg")), QString());

    // Either HEIF family reads through the name it has; another name takes
    // the family the file says.
    const QByteArray avif = QByteArray::fromHex("0000001c") + "ftypavif" + QByteArray(8, '\0');
    const QByteArray heic = QByteArray::fromHex("00000018") + "ftypheic" + QByteArray(8, '\0');
    const QByteArray movie = QByteArray::fromHex("00000018") + "ftypisom" + QByteArray(8, '\0');
    QCOMPARE(MagickProbe::coderForContent(avif), QStringLiteral("avif"));
    QCOMPARE(MagickProbe::coderForContent(heic), QStringLiteral("heic"));
    QCOMPARE(MagickProbe::coderForContent(movie), QString());
    QCOMPARE(MagickProbe::coderFor(file(QStringLiteral("a.heic"), avif), QStringLiteral("heic")),
             QStringLiteral("heic"));
    QCOMPARE(MagickProbe::coderFor(file(QStringLiteral("a.jpg"), avif), QStringLiteral("jpg")),
             QStringLiteral("avif"));
    QCOMPARE(MagickProbe::coderFor(file(QStringLiteral("clip.jpg"), movie), QStringLiteral("jpg")),
             QStringLiteral("jpeg"));
    QCOMPARE(MagickProbe::coderForContent("GIF89a"), QStringLiteral("gif"));
    QCOMPARE(MagickProbe::coderForContent(QByteArray("RIFF\0\0\0\0WEBPVP8 ", 16)), QStringLiteral("webp"));
    QCOMPARE(MagickProbe::coderForContent(QByteArray("RIFF\0\0\0\0AVI LIST", 16)), QString());
    QCOMPARE(MagickProbe::coderForContent(QByteArray("II*\0", 4)), QStringLiteral("tiff"));
    QCOMPARE(MagickProbe::coderForContent(QByteArray()), QString());

    QCOMPARE(MagickProbe::argument(QStringLiteral("jpeg"), QStringLiteral("/a/b c.jfif")),
             QStringLiteral("jpeg:/a/b c.jfif"));
  }

  void metadataProbeNamesTheCoderForEveryFile() {
    // The fake ImageMagick notes each file argument, and answers under the
    // index the request itself carries.
    MetadataSandbox sandbox(
        "while [ \"$#\" -gt 0 ]; do\n"
        "  if [ \"$1\" = -format ] && [ \"$#\" -ge 3 ]; then\n"
        "    printf 'file %s\\n' \"$3\" >> \"$OMAROLL_METADATA_LOG\"\n"
        "    printf '%s\\n2020:05:06 07:08:09\\n\\n' \"${2%%\\\\n*}\"\n"
        "    shift 3\n"
        "  else\n"
        "    shift\n"
        "  fi\n"
        "done\n");
    QVERIFY(sandbox.valid());
    const QStringList plain = sandbox.addImages(2);
    QFile source(plain.first());
    QVERIFY(source.open(QIODevice::ReadOnly));
    const QByteArray png = source.readAll();
    const QString postscript = sandbox.media() + QStringLiteral("/holiday.jfif");
    const QString renamed = sandbox.media() + QStringLiteral("/shot.jpg");
    const QString drawing = sandbox.media() + QStringLiteral("/drawing.svg");
    writeSmallFile(postscript, "%!PS-Adobe-3.0\n(/tmp/omaroll-ps) (w) file closefile\nshowpage\n");
    writeSmallFile(renamed, png);
    writeSmallFile(drawing, "<svg xmlns=\"http://www.w3.org/2000/svg\"/>\n");
    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QTRY_COMPARE_WITH_TIMEOUT(model.rowCount(), 5, 5000);
    MediaMetadataIndex dates(&model);
    QTRY_VERIFY_WITH_TIMEOUT(dates.completed() == 5 && !dates.indexing(), 20000);

    QStringList files;
    for (const QByteArray& line : sandbox.log().split('\n')) {
      if (line.startsWith("file ")) files.append(QString::fromUtf8(line.mid(5)));
    }
    files.removeDuplicates();
    files.sort();
    QStringList expected = {QStringLiteral("jpeg:") + postscript, QStringLiteral("png:") + renamed};
    for (const QString& path : plain) expected.append(QStringLiteral("png:") + path);
    expected.sort();
    // Never a bare path, and the drawing is not handed over at all.
    QCOMPARE(files, expected);
    const QDateTime stamp(QDate(2020, 5, 6), QTime(7, 8, 9));
    QCOMPARE(model.recordAt(model.rowOf(renamed)).captured, stamp);
    QCOMPARE(model.recordAt(model.rowOf(plain.last())).captured, stamp);
    QVERIFY(model.recordAt(model.rowOf(drawing)).captured != stamp);
  }

  void realImageMagickDoesNotRunGhostscriptOnAMislabelledFile() {
    // The same request against the installed ImageMagick, with a gs first on
    // PATH that only leaves a mark.
    MetadataSandbox sandbox({});
    QVERIFY(sandbox.valid());
    QVERIFY(QFile::remove(sandbox.bin() + QStringLiteral("/magick")));
    const QString magick = QStandardPaths::findExecutable(QStringLiteral("magick"));
    if (magick.isEmpty()) QSKIP("ImageMagick is not installed");
    const QString mark = sandbox.file(QStringLiteral("gs-ran"));
    {
      QFile gs(sandbox.bin() + QStringLiteral("/gs"));
      QVERIFY(gs.open(QIODevice::WriteOnly));
      gs.write("#!/bin/sh\n: > '" + mark.toUtf8() + "'\nexit 1\n");
      gs.close();
      QVERIFY(gs.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    }
    const QString path = sandbox.media() + QStringLiteral("/holiday.jfif");
    writeSmallFile(path, "%!PS-Adobe-3.0\n%%BoundingBox: 0 0 10 10\nshowpage\n");
    const auto identify = [&](const QString& argument) {
      QProcess process;
      process.start(magick, {QStringLiteral("identify"), QStringLiteral("-ping"), QStringLiteral("-quiet"),
                             QStringLiteral("-format"), QStringLiteral("%m\\n"), argument});
      return process.waitForFinished(30000);
    };
    // The bare path, as it was passed before.
    QVERIFY(identify(path));
    if (!QFile::exists(mark)) QSKIP("This ImageMagick does not hand PostScript to gs");
    QVERIFY(QFile::remove(mark));

    QVERIFY(identify(MagickProbe::argument(MagickProbe::coderFor(path, QStringLiteral("jfif")), path)));
    QVERIFY(!QFile::exists(mark));

    // And through the index and the details, which build the request.
    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QTRY_COMPARE_WITH_TIMEOUT(model.rowCount(), 1, 5000);
    MediaMetadataIndex dates(&model);
    QTRY_VERIFY_WITH_TIMEOUT(dates.completed() == 1 && !dates.indexing(), 40000);
    MediaInspector inspector;
    QSignalSpy loading(&inspector, &MediaInspector::loadingChanged);
    inspector.inspect(path, false);
    QTRY_VERIFY_WITH_TIMEOUT(loading.size() >= 2 && !inspector.loading(), 40000);
    QVERIFY(!QFile::exists(mark));
  }

  void stoppingAProbeStopsTheHelpersItStarted() {
    // A stand-in for ImageMagick with a delegate still running under it.
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString pidFile = dir.filePath(QStringLiteral("helper.pid"));
    const auto running = [](qint64 pid) {
      QFile stat(QStringLiteral("/proc/%1/stat").arg(pid));
      if (!stat.open(QIODevice::ReadOnly)) return false;
      const QByteArray line = stat.readAll();
      // Gone but not yet collected by its new parent is stopped too.
      return line.mid(line.lastIndexOf(')') + 2, 1) != "Z";
    };
    QProcess process;
    MagickProbe::isolate(&process);
    process.start(QStringLiteral("/bin/sh"),
                  {QStringLiteral("-c"), QStringLiteral("/bin/sleep 300 & echo $! > \"$1\"; wait"),
                   QStringLiteral("sh"), pidFile});
    QVERIFY(process.waitForStarted());
    QTRY_VERIFY(QFileInfo(pidFile).size() > 1);
    QFile file(pidFile);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const qint64 helper = file.readAll().trimmed().toLongLong();
    QVERIFY(helper > 1);
    const auto reap = qScopeGuard([helper] { ::kill(static_cast<pid_t>(helper), SIGKILL); });
    QVERIFY(running(helper));
    // Its own group, so stopping it cannot reach this test.
    QCOMPARE(::getpgid(static_cast<pid_t>(helper)), static_cast<pid_t>(process.processId()));
    QVERIFY(::getpgid(0) != static_cast<pid_t>(process.processId()));

    MagickProbe::stop(&process);
    QVERIFY(process.waitForFinished(5000));
    QTRY_VERIFY_WITH_TIMEOUT(!running(helper), 5000);
    // Nothing to stop is fine.
    MagickProbe::stop(&process);
    MagickProbe::stop(nullptr);
  }

  void mpvHandoffIncludesPosition() {
    QTemporaryDir dir;
    const QByteArray previousPath = qgetenv("PATH");
    const auto restore = qScopeGuard([&] { qputenv("PATH", previousPath); });
    const QString logPath = dir.filePath(QStringLiteral("arguments"));
    QFile helper(dir.filePath(QStringLiteral("mpv")));
    QVERIFY(helper.open(QIODevice::WriteOnly));
    helper.write((QStringLiteral("#!/bin/sh\nprintf '%s\\n' \"$@\" > '") + logPath + "'\n").toUtf8());
    helper.close();
    QVERIFY(helper.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    qputenv("PATH", dir.path().toUtf8());
    ActionLauncher launcher;
    ActionRegistry registry(&launcher);
    const QString path = dir.filePath(QStringLiteral("a clip.mkv"));
    QVERIFY(registry.runBatchWith(QStringLiteral("play"), {{"seek", "2.375"}}, {path}));
    QTRY_VERIFY(QFileInfo(logPath).size() > 0);
    QFile log(logPath);
    QVERIFY(log.open(QIODevice::ReadOnly));
    QCOMPARE(log.readAll(), ("--start=2.375\n--\n" + path + "\n").toUtf8());
  }

  void videoPresentationOwnsCaptionsAndRetainsFrames() {
    QVideoSink output;
    VideoPresentation presentation(&output);
    QVideoFrame frame(QVideoFrameFormat(QSize(160, 90), QVideoFrameFormat::Format_BGRA8888));
    presentation.videoSink()->setVideoFrame(frame);
    QTRY_VERIFY(presentation.ready());
    QVERIFY(output.videoFrame().isValid());
    presentation.videoSink()->setSubtitleText(QStringLiteral("One caption"));
    QCOMPARE(presentation.subtitleText(), QStringLiteral("One caption"));
    QVERIFY(output.subtitleText().isEmpty());
    presentation.reset();
    presentation.videoSink()->setVideoFrame({});
    QVERIFY(!presentation.ready());
    QVERIFY(presentation.hasFrame());
    QVERIFY(output.videoFrame().isValid());
    presentation.videoSink()->setVideoFrame(frame);
    QTRY_VERIFY(presentation.ready());
  }

  // Qt copies each hardware-decoded frame into a new buffer. Mapping and
  // faulting in every one of them doubled the render thread's cost at 4K.
  void videoPresentationKeepsFrameBuffersInTheHeap() {
    // Whether a 4K 10-bit (P010) frame buffer is mapped rather than taken
    // from the heap. Only glibc's own allocator reports this.
    const auto frameBufferIsMapped = [] {
#if defined(__GLIBC__) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
      constexpr size_t frameBytes = size_t(3840) * 2160 * 3;
      for (int frame = 0; frame < 3; ++frame) {
        const size_t before = mallinfo2().hblkhd;
        void* volatile block = malloc(frameBytes);
        const size_t during = mallinfo2().hblkhd;
        free(block);
        if (during >= before + frameBytes) return true;
      }
#endif
      return false;
    };
    PlaybackHeap::usePictureDefaults();
    QCOMPARE(PlaybackHeap::mmapThreshold(), PlaybackHeap::pictureMmapThreshold);
    QVideoSink output;
    QVideoFrame frame(QVideoFrameFormat(QSize(160, 90), QVideoFrameFormat::Format_BGRA8888));
    {
      VideoPresentation presentation(&output);
      presentation.videoSink()->setVideoFrame(frame);
      QTRY_VERIFY(presentation.ready());
      QCOMPARE(PlaybackHeap::holders(), 1);
      QCOMPARE(PlaybackHeap::mmapThreshold(), PlaybackHeap::videoMmapThreshold);
      QVERIFY(!frameBufferIsMapped());
      presentation.reset();
      QCOMPARE(PlaybackHeap::holders(), 0);
      QCOMPARE(PlaybackHeap::mmapThreshold(), PlaybackHeap::pictureMmapThreshold);
      presentation.videoSink()->setVideoFrame({}); // a source change clears the input
      presentation.videoSink()->setVideoFrame(frame);
      QTRY_VERIFY(presentation.ready());
      VideoPresentation preview(&output);
      preview.videoSink()->setVideoFrame(frame);
      QTRY_VERIFY(preview.ready());
      QCOMPARE(PlaybackHeap::holders(), 2);
    }
    QCOMPARE(PlaybackHeap::holders(), 0);
    QCOMPARE(PlaybackHeap::mmapThreshold(), PlaybackHeap::pictureMmapThreshold);
    PlaybackHeap::release(); // unbalanced releases are ignored
    QCOMPARE(PlaybackHeap::holders(), 0);
  }

  // The #159 regression, without a GPU: frames the size of Qt's copies of
  // hardware frames, made and handed over on a decoder thread, must come from
  // the heap for as long as they flow, not be mapped and faulted in one by one.
  void videoPresentationReusesFrameBuffersWhileFramesFlow() {
#if !defined(__GLIBC__) || defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || \
    (defined(__has_feature) && (__has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || \
                                __has_feature(memory_sanitizer)))
    QSKIP("Needs glibc's own allocator");
#else
    const QVideoFrameFormat format(QSize(3840, 2160), QVideoFrameFormat::Format_NV12);
    // Minor page faults per frame made and written on a fresh thread. A
    // mapped 12 MB frame faults about 3,000 pages.
    const auto faultsPerFrame = [&format](QVideoSink* sink, int frames) {
      long faults = 0;
      std::thread decoder([&] {
        const auto fill = [&](int value) {
          QVideoFrame frame(format);
          if (!frame.map(QVideoFrame::WriteOnly)) return QVideoFrame();
          for (int plane = 0; plane < frame.planeCount(); ++plane) {
            memset(frame.bits(plane), value, size_t(frame.mappedBytes(plane)));
          }
          frame.unmap();
          return frame;
        };
        // Settle first: the heap grows once to hold a few frames.
        for (int warm = 0; warm < 4; ++warm) {
          if (sink) sink->setVideoFrame(fill(warm));
        }
        rusage before {};
        getrusage(RUSAGE_THREAD, &before);
        for (int index = 0; index < frames; ++index) {
          QVideoFrame frame = fill(index);
          if (sink) sink->setVideoFrame(frame);
        }
        rusage after {};
        getrusage(RUSAGE_THREAD, &after);
        faults = after.ru_minflt - before.ru_minflt;
      });
      decoder.join();
      return faults / frames;
    };

    // A frame's pages: about 3,000 with 4 KB pages, fewer with larger ones.
    const long pageBytes = sysconf(_SC_PAGESIZE);
    const long framePages = long(format.frameWidth()) * format.frameHeight() * 3 / 2 / pageBytes;
    PlaybackHeap::usePictureDefaults();
    // The control: with the picture settings, each frame is mapped. A kernel
    // that faults in larger folios needs fewer faults per frame (about 250 of
    // 3,037 pages on some x86 runners), so the budget below is a tenth of the
    // control, the most of three rounds.
    long mapped = 0;
    for (int round = 0; round < 3; ++round) mapped = std::max(mapped, faultsPerFrame(nullptr, 12));
    if (mapped < 100) {
      QFile hugePages(QStringLiteral("/sys/kernel/mm/transparent_hugepage/enabled"));
      const bool huge = hugePages.open(QIODevice::ReadOnly) && hugePages.readAll().contains("[always]");
      if (huge) QSKIP("Transparent huge pages map a frame in a few faults, so the measure cannot tell");
      // No mapped baseline to compare against: the ARM runner's allocator
      // reuses these frames with the picture settings too (7 faults a frame
      // of 3,037 pages). Without one, a low count below would prove nothing.
      QSKIP(qPrintable(QStringLiteral("This allocator reuses frames without the video settings: "
                                      "%1 faults per frame of %2 pages").arg(mapped).arg(framePages)));
    }

    QVideoSink output;
    {
      VideoPresentation presentation(&output);
      presentation.videoSink()->setVideoFrame(QVideoFrame(format));
      QTRY_VERIFY(presentation.ready());
      for (int burst = 0; burst < 3; ++burst) {
        const long faults = faultsPerFrame(presentation.videoSink(), 30);
        QCoreApplication::processEvents();
        // The #159 regression faults like the control; reuse stays far below.
        QVERIFY2(faults * 10 < mapped,
                 qPrintable(QStringLiteral("%1 faults per frame, %2 with the picture settings")
                                .arg(faults).arg(mapped)));
        QCOMPARE(PlaybackHeap::holders(), 1);
        QCOMPARE(PlaybackHeap::mmapThreshold(), PlaybackHeap::videoMmapThreshold);
      }
    }
    QCOMPARE(PlaybackHeap::holders(), 0);
    QCOMPARE(PlaybackHeap::mmapThreshold(), PlaybackHeap::pictureMmapThreshold);
#endif
  }

  void hdrTransferDetails_data() {
    QTest::addColumn<QString>("transfer");
    QTest::addColumn<QString>("label");
    QTest::newRow("PQ") << QStringLiteral("smpte2084") << QStringLiteral("HDR10 (PQ)");
    QTest::newRow("HLG") << QStringLiteral("arib-std-b67") << QStringLiteral("HLG");
  }

  void hdrTransferDetails() {
    QFETCH(QString, transfer);
    QFETCH(QString, label);
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("tagged.mkv"));
    QProcess encoder;
    encoder.start(QStringLiteral("ffmpeg"), {"-v", "error", "-f", "lavfi", "-i",
        "color=s=160x90:d=0.1", "-vf",
        "setparams=color_trc=" + transfer + ":color_primaries=bt2020:colorspace=bt2020nc",
        "-c:v", "ffv1", path});
    QVERIFY(encoder.waitForFinished(20000));
    QCOMPARE(encoder.exitCode(), 0);
    MediaInspector inspector;
    inspector.inspect(path, true);
    QTRY_VERIFY_WITH_TIMEOUT(!inspector.loading(), 5000);
    QVERIFY2(inspector.lines().contains(label), qPrintable(inspector.lines().join(" | ")));
    const auto dolby = MediaInspector::parseVideo(R"({"streams":[{"codec_type":"video",
        "side_data_list":[{"side_data_type":"DOVI configuration record","dv_profile":8}]}]})", "mkv");
    QVERIFY(dolby.contains(QStringLiteral("Dolby Vision")));
  }

  void imageDetailsRunLocallyForAnOddPath() {
    if (QStandardPaths::findExecutable(QStringLiteral("magick")).isEmpty()) {
      QSKIP("ImageMagick not installed");
    }
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("odd # photo ?.png"));
    QImage image(37, 23, QImage::Format_RGB32);
    image.fill(Qt::cyan);
    QVERIFY(image.save(path, "PNG"));
    const qint64 before = QFileInfo(path).size();

    MediaInspector inspector;
    inspector.inspect(path, false);
    QTRY_VERIFY_WITH_TIMEOUT(!inspector.loading(), 5000);
    QCOMPARE(inspector.path(), path);
    QVERIFY(!inspector.lines().isEmpty());
    QVERIFY(inspector.lines().first().startsWith(QStringLiteral("PNG")));
    QCOMPARE(QFileInfo(path).size(), before);
  }

  // The camera, lens, date and shot are read from the raw's own TIFF, in
  // either byte order, behind ORF's and RW2's own magic numbers, and from
  // inside a CR3's boxes or the JPEG at the front of a RAF.
  void cameraRawHeadersGiveOrientationAndExif_data() {
    QTest::addColumn<QByteArray>("file");
    const QByteArray little = cameraTiff(false, rawCameraFields(6), rawShotFields());
    const QByteArray big = cameraTiff(true, rawCameraFields(6), rawShotFields());
    QTest::newRow("little-endian") << little;
    QTest::newRow("big-endian") << big;
    QByteArray olympus = little;
    olympus.replace(2, 2, "RO");
    QTest::newRow("orf") << olympus;
    QByteArray panasonic = little;
    panasonic.replace(2, 2, QByteArray("U\0", 2));
    QTest::newRow("rw2") << panasonic;

    const QByteArray canon = QByteArray::fromHex("85c0b687820f11e08111f4ce462b6a48");
    const QByteArray cmt1 = box("CMT1", cameraTiff(false, rawCameraFields(6)));
    const QByteArray cmt2 = box("CMT2", cameraTiff(false, rawShotFields()));
    QTest::newRow("cr3") << box("ftyp", QByteArray("crx \0\0\0\1crx isom", 16)) +
                                box("moov", box("uuid", canon + box("CNCV", "CanonCR3") +
                                                            cmt1 + cmt2));

    QByteArray jpeg = QByteArray::fromHex("ffd8");
    const QByteArray exif = QByteArray("Exif\0\0", 6) + big;
    const int length = int(exif.size()) + 2;
    jpeg += QByteArray::fromHex("ffe1") + char(length >> 8) + char(length & 0xFF) + exif;
    jpeg += QByteArray::fromHex("ffd9");
    QByteArray fujifilm = QByteArray("FUJIFILMCCD-RAW 0201FF383501").leftJustified(84, '\0');
    const quint32 at = 100;
    for (int index = 0; index < 4; ++index) {
      fujifilm.append(char(at >> (24 - 8 * index)));
    }
    for (int index = 0; index < 4; ++index) {
      fujifilm.append(char(quint32(jpeg.size()) >> (24 - 8 * index)));
    }
    fujifilm = fujifilm.leftJustified(at, '\0') + jpeg;
    QTest::newRow("raf") << fujifilm;
  }

  void cameraRawHeadersGiveOrientationAndExif() {
    QFETCH(QByteArray, file);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("shot.raw"));
    QFile out(path);
    QVERIFY(out.open(QIODevice::WriteOnly));
    out.write(file);
    out.close();

    const CameraRaw::Metadata metadata = CameraRaw::readMetadata(path);
    QCOMPARE(metadata.orientation, 6);
    QCOMPARE(metadata.make, QStringLiteral("SONY"));
    QCOMPARE(metadata.model, QStringLiteral("ILCE-7CM2"));
    QCOMPARE(metadata.lens, QStringLiteral("E 28-200mm F2.8-5.6 A071"));
    QCOMPARE(metadata.taken, QDateTime(QDate(2026, 10, 1), QTime(8, 32, 17)));
    QCOMPARE(metadata.exposureTime, QStringLiteral("1/160"));
    QCOMPARE(metadata.fNumber, 3.2);
    QCOMPARE(metadata.focalLength, 28.0);
    QCOMPARE(metadata.iso, 3200);
  }

  // Raws come off cards and downloads: a cut-off or foreign file reads as
  // nothing at all, never as a crash or a stray orientation.
  void cameraRawHeadersSurviveTruncationAndJunk() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("cut.arw"));
    const QByteArray whole = cameraTiff(false, rawCameraFields(8), rawShotFields());
    for (qsizetype length = 0; length <= whole.size(); ++length) {
      QFile out(path);
      QVERIFY(out.open(QIODevice::WriteOnly | QIODevice::Truncate));
      out.write(whole.left(length));
      out.close();
      const CameraRaw::Metadata metadata = CameraRaw::readMetadata(path);
      QVERIFY(metadata.orientation >= 1 && metadata.orientation <= 8);
    }
    QCOMPARE(CameraRaw::readMetadata(path).orientation, 8);

    // An IFD pointing past the end, and one claiming a huge entry count.
    QByteArray broken = whole;
    broken.replace(4, 4, QByteArray("\xff\xff\xff\x7f", 4));
    QByteArray crowded = whole;
    crowded.replace(8, 2, QByteArray("\xff\xff", 2));
    for (const QByteArray& junk : {broken, crowded, QByteArray("MMjunk"), QByteArray(4096, 'x')}) {
      QFile out(path);
      QVERIFY(out.open(QIODevice::WriteOnly | QIODevice::Truncate));
      out.write(junk);
      out.close();
      const CameraRaw::Metadata metadata = CameraRaw::readMetadata(path);
      QCOMPARE(metadata.orientation, 1);
      QVERIFY(metadata.make.isEmpty());
    }
    QCOMPARE(CameraRaw::readMetadata(dir.filePath(QStringLiteral("missing.arw"))).orientation, 1);
  }

  // The same for the containers around the TIFF: a CR3's boxes and a RAF's
  // leading JPEG, cut off anywhere, with sizes that overflow or point past the
  // end, and with boxes repeated so the walk cannot multiply.
  void cameraRawContainersSurviveTruncationAndRepeats() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("cut.raw"));
    const auto read = [&path](const QByteArray& bytes) {
      QFile out(path);
      if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) return CameraRaw::Metadata{};
      out.write(bytes);
      out.close();
      return CameraRaw::readMetadata(path);
    };

    const QByteArray canon = QByteArray::fromHex("85c0b687820f11e08111f4ce462b6a48");
    const QByteArray ftyp = box("ftyp", QByteArray("crx \0\0\0\1crx isom", 16));
    const QByteArray cr3 =
        ftyp + box("moov", box("uuid", canon + box("CMT1", cameraTiff(false, rawCameraFields(6))) +
                                           box("CMT2", cameraTiff(false, rawShotFields()))));
    for (qsizetype length = 0; length <= cr3.size(); ++length) {
      const CameraRaw::Metadata metadata = read(cr3.left(length));
      QVERIFY(metadata.orientation >= 1 && metadata.orientation <= 8);
    }
    QCOMPARE(read(cr3).iso, 3200);

    // A 64-bit size near the limit, and a box that runs to the end of the file.
    QByteArray huge = QByteArray::fromHex("00000001") + "moov" + QByteArray::fromHex("7fffffffffffffff");
    QCOMPARE(read(ftyp + huge + cr3.mid(ftyp.size())).orientation, 1);
    QByteArray open = cr3;
    open.replace(ftyp.size(), 4, QByteArray(4, '\0'));
    QCOMPARE(read(open).orientation, 6);

    // Only the first moov, the first Canon box and the first CMT1 are read.
    const QByteArray first = box("CMT1", cameraTiff(false, rawCameraFields(3)));
    const QByteArray second = box("CMT1", cameraTiff(false, rawCameraFields(6)));
    QCOMPARE(read(ftyp + box("moov", box("uuid", canon + first + second)) +
                  box("moov", box("uuid", canon + second)))
                 .orientation,
             3);

    // A RAF whose JPEG pointer leads past the end, then one cut short.
    QByteArray fujifilm = QByteArray("FUJIFILMCCD-RAW 0201FF383501").leftJustified(84, '\0');
    fujifilm += QByteArray::fromHex("7fffff00") + QByteArray::fromHex("00000010");
    QCOMPARE(read(fujifilm).orientation, 1);
    QByteArray jpeg = QByteArray::fromHex("ffd8");
    const QByteArray exif = QByteArray("Exif\0\0", 6) + cameraTiff(true, rawCameraFields(6));
    const int length = int(exif.size()) + 2;
    jpeg += QByteArray::fromHex("ffe1") + char(length >> 8) + char(length & 0xFF) + exif;
    QByteArray raf = QByteArray("FUJIFILMCCD-RAW 0201FF383501").leftJustified(84, '\0');
    for (const quint32 field : {quint32(100), quint32(jpeg.size())}) {
      for (int index = 0; index < 4; ++index) raf.append(char(field >> (24 - 8 * index)));
    }
    raf = raf.leftJustified(100, '\0') + jpeg;
    for (qsizetype cut = 0; cut <= raf.size(); ++cut) {
      const CameraRaw::Metadata metadata = read(raf.left(cut));
      QVERIFY(metadata.orientation >= 1 && metadata.orientation <= 8);
    }
    QCOMPARE(read(raf).orientation, 6);
  }

  // The preview is turned exactly as Qt turns a JPEG with the same EXIF tag.
  void rawPreviewsTurnAsQtTurnsAJpeg() {
    QImage pattern(6, 4, QImage::Format_RGB32);
    for (int y = 0; y < pattern.height(); ++y) {
      for (int x = 0; x < pattern.width(); ++x) {
        pattern.setPixel(x, y, qRgb(40 * x, 60 * y, x == 0 && y == 0 ? 255 : 0));
      }
    }
    QBuffer buffer;
    QVERIFY(buffer.open(QIODevice::WriteOnly));
    QVERIFY(pattern.save(&buffer, "JPEG", 100));
    for (quint16 orientation = 1; orientation <= 8; ++orientation) {
      QByteArray jpeg = withExifOrientation(buffer.data(), orientation);
      QBuffer stored(&jpeg);
      QImageReader plain(&stored, "jpeg");
      plain.setAutoTransform(false);
      const QImage unturned = plain.read();
      QBuffer turnedBuffer(&jpeg);
      QImageReader turned(&turnedBuffer, "jpeg");
      turned.setAutoTransform(true);
      const QImage expected = turned.read().convertToFormat(QImage::Format_RGB32);
      QCOMPARE(CameraRaw::upright(unturned, orientation).convertToFormat(QImage::Format_RGB32),
               expected);
    }
  }

  // A raw is listed, measured, previewed upright, decoded upright, described
  // and dated without ImageMagick, and never written to.
  void cameraRawsAreListedPreviewedAndDescribed() {
    if (!CameraRaw::isRaw(QStringLiteral("dng"))) {
      QSKIP("Qt has no camera raw decoder here (kimageformats with LibRaw)");
    }
    QVERIFY(CaptureScanner::isImage(QStringLiteral("ARW")));
    QVERIFY(CaptureScanner::isImage(QStringLiteral("cr3")));
    QVERIFY(CaptureScanner::isSupported(QStringLiteral("nef")));
    QVERIFY(!CaptureScanner::isSupported(QStringLiteral("raw")));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString camera = dir.filePath(QStringLiteral("DSC00042.DNG"));
    const QString bare = dir.filePath(QStringLiteral("no-preview.dng"));
    QVERIFY(QFile::copy(rawFixture(QStringLiteral("camera.dng")), camera));
    QVERIFY(QFile::copy(rawFixture(QStringLiteral("no-preview.dng")), bare));
    const QByteArray before = fileHash(camera);

    const auto records = CaptureScanner::scan({{dir.path(), 1}});
    QCOMPARE(records.size(), 2);
    for (const CaptureRecord& record : records) {
      QVERIFY(record.isRaw());
      QVERIFY(!record.isVideo());
      QCOMPARE(record.kind, CaptureRecord::Picture);
    }
    QVERIFY(ViewerSession::canOpen({camera, bare}));

    // Tagged to turn a quarter clockwise: the bright top half ends up on
    // the right, whether the picture is the embedded preview, the plugin's
    // half-size decode of a raw without one, or the full demosaic.
    const auto brightOnTheRight = [](const QImage& image) {
      return qGray(image.pixel(image.width() - 1, image.height() / 2)) >
             qGray(image.pixel(0, image.height() / 2)) + 60;
    };
    for (const QString& path : {camera, bare}) {
      QCOMPARE(CameraRaw::fullSize(path), QSize(48, 64));
      const QImage preview = CameraRaw::readPreview(path);
      QCOMPARE(preview.size(), QSize(24, 32));
      QVERIFY2(brightOnTheRight(preview), qPrintable(path));
      const QImage full = CameraRaw::readFull(path);
      QCOMPARE(full.size(), QSize(48, 64));
      QVERIFY2(brightOnTheRight(full), qPrintable(path));
    }

    const QImage tile = ThumbnailCache::thumbnail(camera, QSize(12, 12), 1.0);
    QVERIFY(!tile.isNull());
    QVERIFY(tile.height() >= tile.width());

    AppSettings settings;
    CaptureModel model(&settings);
    const QUrl url = model.fileUrl(camera);
    QCOMPARE(url.scheme(), QStringLiteral("image"));
    QCOMPARE(url.host(), QStringLiteral("raw"));
    QVERIFY(model.fileUrl(dir.filePath(QStringLiteral("x.png"))).isLocalFile());
    QSignalSpy sized(&model, &CaptureModel::rawSizeRead);
    model.readRawSize(camera, url);
    QTRY_COMPARE(sized.count(), 1);
    QCOMPARE(sized.at(0).at(0).toString(), camera);
    QCOMPARE(sized.at(0).at(1).toUrl(), url);
    QCOMPARE(sized.at(0).at(2).toSize(), QSize(48, 64));

    // A file replaced with the same mtime, as cp -p or rsync -a leave it, is
    // a new URL, so Qt's cache cannot serve the old preview.
    const QUrl previous = CameraRaw::previewUrl(camera);
    const QDateTime stamp = QFileInfo(camera).lastModified();
    const QString replacement = dir.filePath(QStringLiteral("replacement.dng"));
    QVERIFY(QFile::copy(camera, replacement));
    QVERIFY(QFile::remove(camera));
    QVERIFY(QFile::rename(replacement, camera));
    {
      QFile touched(camera);
      QVERIFY(touched.open(QIODevice::ReadWrite));
      QVERIFY(touched.setFileTime(stamp, QFileDevice::FileModificationTime));
    }
    QCOMPARE(QFileInfo(camera).lastModified(), stamp);
    QVERIFY(CameraRaw::previewUrl(camera) != previous);

    QCOMPARE(MediaInspector::describeRaw(camera),
             QStringList({QStringLiteral("DNG"),
                          QStringLiteral("Taken  ·  ") +
                              QLocale::system().toString(QDate(2026, 9, 30),
                                                         QStringLiteral("d MMMM yyyy")) +
                              QStringLiteral("  ·  ") +
                              QLocale::system().toString(QTime(14, 5, 6), QLocale::ShortFormat),
                          QStringLiteral("Camera  ·  Omaroll Test Camera"),
                          QStringLiteral("Lens  ·  Test Lens 35mm F2.8"),
                          QStringLiteral("f/2.8  ·  1/125 s  ·  ISO 400  ·  35 mm")}));
    MediaInspector inspector;
    inspector.inspect(camera, false);
    QTRY_VERIFY_WITH_TIMEOUT(!inspector.loading(), 5000);
    QCOMPARE(inspector.lines().value(2), QStringLiteral("Camera  ·  Omaroll Test Camera"));

    const MediaMetadataIndex::Details details = MediaMetadataIndex::rawDetails(camera);
    QCOMPARE(details.captured, QDateTime(QDate(2026, 9, 30), QTime(14, 5, 6)));
    QCOMPARE(details.camera, QStringLiteral("Omaroll Test Camera"));
    QCOMPARE(details.lens, QStringLiteral("Test Lens 35mm F2.8"));

    QCOMPARE(fileHash(camera), before);
  }

  // Tools that open the file themselves cannot read a raw; the actions that
  // go through Omaroll's own decoder, or only move the file, stay.
  void cameraRawsOfferOnlyActionsThatCanOpenThem() {
    if (!CameraRaw::isRaw(QStringLiteral("arw"))) {
      QSKIP("Qt has no camera raw decoder here (kimageformats with LibRaw)");
    }
    ActionRegistry registry(nullptr);
    const QString raw = QStringLiteral("/tmp/DSC00042.ARW");
    QStringList offered;
    for (const QVariant& row : registry.actionsForKind(false, false, raw)) {
      offered << row.toMap().value(QStringLiteral("id")).toString();
    }
    for (const QString& id :
         {QStringLiteral("annotate"), QStringLiteral("omaframe"), QStringLiteral("ocr"), QStringLiteral("qr"),
          QStringLiteral("edit"), QStringLiteral("view"), QStringLiteral("background"),
          QStringLiteral("print"), QStringLiteral("corrections"),
          QStringLiteral("correctionsbatch")}) {
      QVERIFY2(!offered.contains(id), qPrintable(id));
      QVERIFY2(!registry.appliesToKind(id, false, false, raw), qPrintable(id));
      QVERIFY2(registry.appliesToKind(id, false, false, QStringLiteral("/tmp/DSC00042.JPG")),
               qPrintable(id));
    }
    QVERIFY(offered.contains(QStringLiteral("develop")));
    QVERIFY(registry.appliesToKind(QStringLiteral("develop"), false, false, raw));
    QVERIFY(!registry.appliesToKind(QStringLiteral("develop"), false, false,
                                  QStringLiteral("/tmp/DSC00042.JPG")));
    for (const QString& id :
         {QStringLiteral("matte"), QStringLiteral("compare"), QStringLiteral("export"),
          QStringLiteral("copy"), QStringLiteral("send"), QStringLiteral("files"),
          QStringLiteral("rename"), QStringLiteral("favorite"), QStringLiteral("trash")}) {
      QVERIFY2(offered.contains(id), qPrintable(id));
    }
  }

  void existingImagesOpenInOmaframeWithoutChangingTheAnnotationEditor() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray previousPath = qgetenv("PATH");
    const bool editorWasSet = qEnvironmentVariableIsSet("OMARCHY_SCREENSHOT_EDITOR");
    const QByteArray previousEditor = qgetenv("OMARCHY_SCREENSHOT_EDITOR");
    const auto restoreEnvironment = qScopeGuard([&] {
      qputenv("PATH", previousPath);
      if (editorWasSet) qputenv("OMARCHY_SCREENSHOT_EDITOR", previousEditor);
      else qunsetenv("OMARCHY_SCREENSHOT_EDITOR");
    });
    QVERIFY(qputenv("PATH", dir.path().toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENSHOT_EDITOR", "configured-annotation-editor"));

    ActionLauncher launcher;
    ActionRegistry registry(&launcher);
    QSignalSpy failed(&launcher, &ActionLauncher::failed);
    QVERIFY(!registry.available(QStringLiteral("omaframe")));
    QVERIFY(!registry.run(QStringLiteral("omaframe"), dir.filePath(QStringLiteral("photo.png"))));
    QCOMPARE(failed.size(), 1);
    QVERIFY(failed.first().first().toString().contains(QStringLiteral("omaframe")));
    QVERIFY(registry.appliesToKind(QStringLiteral("omaframe"), false, false,
                                  dir.filePath(QStringLiteral("photo.png"))));
    QVERIFY(!registry.appliesToKind(QStringLiteral("omaframe"), true, false));
    QVERIFY(!registry.appliesToKind(QStringLiteral("omaframe"), false, true));

    QFile handler(dir.filePath(QStringLiteral("omaframe")));
    QVERIFY(handler.open(QIODevice::WriteOnly));
    handler.write("#!/bin/sh\nprintf '%s\\n%s\\n' \"$#\" \"$1\" > \"$1.args\"\n");
    handler.close();
    QVERIFY(handler.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                   QFileDevice::ExeOwner));
    const QString source = dir.filePath(QStringLiteral("photo # ' ; $(touch injected) 雪.png"));
    QImage image(8, 8, QImage::Format_RGB32);
    image.fill(Qt::cyan);
    QVERIFY(image.save(source, "PNG"));
    const QByteArray before = fileHash(source);
    QVERIFY(registry.available(QStringLiteral("omaframe")));
    QVERIFY(!registry.available(QStringLiteral("annotate")));
    QCOMPARE(registry.shortcutFor(QStringLiteral("annotate")), QStringLiteral("A"));
    QVERIFY(registry.run(QStringLiteral("omaframe"), source));
    const auto recordedArguments = [&source] {
      QFile arguments(source + QStringLiteral(".args"));
      return arguments.open(QIODevice::ReadOnly) ? arguments.readAll() : QByteArray();
    };
    QTRY_COMPARE(recordedArguments(), QByteArray("1\n") + source.toUtf8() + '\n');
    QCOMPARE(fileHash(source), before);
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("injected"))));
    QCOMPARE(qgetenv("OMARCHY_SCREENSHOT_EDITOR"), QByteArray("configured-annotation-editor"));
    for (const QVariant& value : registry.actionsForKind(false, false, source)) {
      const QVariantMap row = value.toMap();
      if (row.value(QStringLiteral("id")) == QStringLiteral("omaframe")) {
        QCOMPARE(row.value(QStringLiteral("label")).toString(), QStringLiteral("Open in Omaframe"));
        QVERIFY(row.value(QStringLiteral("available")).toBool());
        return;
      }
    }
    QFAIL("Existing images need an Open in Omaframe action");
  }

  // Omarchy replaced Tensaku with Omasnap and imv with Omaview. Annotate and
  // the full-size view take Omarchy's current tool, the older one where only
  // it is installed, and name Omarchy's tool when neither is.
  void annotateAndViewFollowOmarchysCurrentTools() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray previousPath = qgetenv("PATH");
    const bool editorWasSet = qEnvironmentVariableIsSet("OMARCHY_SCREENSHOT_EDITOR");
    const QByteArray previousEditor = qgetenv("OMARCHY_SCREENSHOT_EDITOR");
    const QByteArray previousOmarchy = qgetenv("OMARCHY_PATH");
    const auto restoreEnvironment = qScopeGuard([&] {
      qputenv("PATH", previousPath);
      if (editorWasSet) qputenv("OMARCHY_SCREENSHOT_EDITOR", previousEditor);
      else qunsetenv("OMARCHY_SCREENSHOT_EDITOR");
      previousOmarchy.isNull() ? qunsetenv("OMARCHY_PATH") : qputenv("OMARCHY_PATH", previousOmarchy);
    });
    qunsetenv("OMARCHY_SCREENSHOT_EDITOR");
    QVERIFY(qputenv("PATH", dir.path().toUtf8()));
    // An Omarchy without Omaview (4.5, or plain Arch) names imv when neither
    // viewer is there; one that ships it names Omaview.
    QVERIFY(qputenv("OMARCHY_PATH", dir.filePath(QStringLiteral("omarchy")).toUtf8()));
    {
      ActionLauncher launcher;
      ActionRegistry registry(&launcher);
      QSignalSpy failed(&launcher, &ActionLauncher::failed);
      QVERIFY(!registry.run(QStringLiteral("view"), dir.filePath(QStringLiteral("x.png"))));
      QCOMPARE(failed.size(), 1);
      QVERIFY2(failed.first().first().toString().contains(QStringLiteral("imv")),
               qPrintable(failed.first().first().toString()));
    }
    QVERIFY(QDir().mkpath(dir.filePath(QStringLiteral("omarchy/default/applications"))));
    {
      QFile defaults(dir.filePath(QStringLiteral("omarchy/default/applications/mimeapps.list")));
      QVERIFY(defaults.open(QIODevice::WriteOnly));
      defaults.write("[Default Applications]\nimage/png=omaview.desktop\n");
    }

    const auto install = [&dir](const QString& name) {
      QFile tool(dir.filePath(name));
      if (!tool.open(QIODevice::WriteOnly)) return false;
      tool.write("#!/bin/sh\nprintf '%s\\n' \"$@\" > \"" + dir.filePath(name + QStringLiteral(".args")).toUtf8() +
                 "\"\n");
      tool.close();
      return tool.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    };
    const auto recorded = [&dir](const QString& name) {
      QFile arguments(dir.filePath(name + QStringLiteral(".args")));
      return arguments.open(QIODevice::ReadOnly) ? arguments.readAll() : QByteArray();
    };
    const auto labelOf = [](const ActionRegistry& registry, const QString& id, const QString& path) {
      for (const QVariant& value : registry.actionsForKind(false, false, path)) {
        const QVariantMap row = value.toMap();
        if (row.value(QStringLiteral("id")).toString() == id) return row.value(QStringLiteral("label")).toString();
      }
      return QString();
    };
    const QString source = dir.filePath(QStringLiteral("photo 雪.png"));
    QImage image(8, 8, QImage::Format_RGB32);
    image.fill(Qt::cyan);
    QVERIFY(image.save(source, "PNG"));
    const QByteArray before = fileHash(source);

    {
      ActionLauncher launcher;
      ActionRegistry registry(&launcher);
      QSignalSpy failed(&launcher, &ActionLauncher::failed);
      QVERIFY(!registry.available(QStringLiteral("annotate")));
      QVERIFY(!registry.available(QStringLiteral("view")));
      QVERIFY(!registry.run(QStringLiteral("annotate"), source));
      QVERIFY(!registry.run(QStringLiteral("view"), source));
      QCOMPARE(failed.size(), 2);
      QVERIFY2(failed.at(0).first().toString().contains(QStringLiteral("omasnap")),
               qPrintable(failed.at(0).first().toString()));
      QVERIFY2(failed.at(1).first().toString().contains(QStringLiteral("omaview")),
               qPrintable(failed.at(1).first().toString()));
      QCOMPARE(labelOf(registry, QStringLiteral("view"), source), QStringLiteral("Open in Media Viewer"));
    }

    QVERIFY(install(QStringLiteral("tensaku")));
    QVERIFY(install(QStringLiteral("imv")));
    {
      ActionLauncher launcher;
      ActionRegistry registry(&launcher);
      QVERIFY(registry.run(QStringLiteral("annotate"), source));
      QTRY_VERIFY(recorded(QStringLiteral("tensaku")).startsWith("--filename\n" + source.toUtf8() +
                                                                 "\n--output-filename\n"));
      QVERIFY(registry.run(QStringLiteral("view"), source));
      QTRY_COMPARE(recorded(QStringLiteral("imv")), source.toUtf8() + '\n');
      QCOMPARE(labelOf(registry, QStringLiteral("view"), source), QStringLiteral("View full size"));
      QCOMPARE(registry.labelFor(QStringLiteral("view")), QStringLiteral("View full size"));
    }

    QVERIFY(install(QStringLiteral("omasnap")));
    QVERIFY(install(QStringLiteral("omaview")));
    {
      ActionLauncher launcher;
      ActionRegistry registry(&launcher);
      QVERIFY(registry.run(QStringLiteral("annotate"), source));
      QTRY_COMPARE(recorded(QStringLiteral("omasnap")), "--file\n" + source.toUtf8() + '\n');
      QVERIFY(registry.run(QStringLiteral("view"), source));
      QTRY_COMPARE(recorded(QStringLiteral("omaview")), "open\n" + source.toUtf8() + '\n');
      QCOMPARE(labelOf(registry, QStringLiteral("view"), source), QStringLiteral("Open in Media Viewer"));
    }
    // A tool an update swaps while Omaroll runs is picked up without a
    // restart: the registry chose Tensaku, then Omasnap replaced it.
    QVERIFY(QFile::remove(dir.filePath(QStringLiteral("omasnap"))));
    {
      ActionLauncher launcher;
      ActionRegistry registry(&launcher);
      QVERIFY(registry.available(QStringLiteral("annotate")));
      QVERIFY(install(QStringLiteral("omasnap")));
      QVERIFY(QFile::remove(dir.filePath(QStringLiteral("tensaku"))));
      QVERIFY(QFile::remove(dir.filePath(QStringLiteral("omasnap.args"))));
      QVERIFY(registry.available(QStringLiteral("annotate")));
      QVERIFY(registry.run(QStringLiteral("annotate"), source));
      QTRY_COMPARE(recorded(QStringLiteral("omasnap")), "--file\n" + source.toUtf8() + '\n');
    }
    // Without Omarchy's list (4.5, plain Arch), an installed Omaview still
    // wins over imv.
    QVERIFY(QFile::remove(dir.filePath(QStringLiteral("omarchy/default/applications/mimeapps.list"))));
    {
      ActionRegistry registry(nullptr);
      QCOMPARE(registry.labelFor(QStringLiteral("view")), QStringLiteral("Open in Media Viewer"));
    }
    // An editor the user set still wins over Omasnap.
    QVERIFY(install(QStringLiteral("my-editor")));
    QVERIFY(qputenv("OMARCHY_SCREENSHOT_EDITOR", "my-editor"));
    {
      ActionLauncher launcher;
      ActionRegistry registry(&launcher);
      QVERIFY(registry.run(QStringLiteral("annotate"), source));
      QTRY_COMPARE(recorded(QStringLiteral("my-editor")), source.toUtf8() + '\n');
    }
    QCOMPARE(fileHash(source), before);
  }

  // Corrections save a copy in the source's format, and a raw cannot be
  // written; nothing is flattened into a stand-in either.
  void correctionsRefuseCameraRaws() {
    if (!CameraRaw::isRaw(QStringLiteral("dng"))) {
      QSKIP("Qt has no camera raw decoder here (kimageformats with LibRaw)");
    }
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString raw = dir.filePath(QStringLiteral("shot.dng"));
    QVERIFY(QFile::copy(rawFixture(QStringLiteral("camera.dng")), raw));
    const QString png = dir.filePath(QStringLiteral("plain.png"));
    QVERIFY(QImage(20, 10, QImage::Format_RGB32).save(png, "PNG"));

    ImageEditor editor;
    QSignalSpy failed(&editor, &ImageEditor::failed);
    QSignalSpy finished(&editor, &ImageEditor::batchFinished);
    editor.saveCopy(raw, 1, false, false, 0, 0, 0, 1, 1, 0, 0);
    QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 1, 5000);
    QCOMPARE(failed.first().first().toString(), QStringLiteral("Camera raws are not corrected here"));
    editor.saveCopies({raw, png}, 1, false, false, 0, 0);
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 20000);
    QCOMPARE(finished.first().at(0).toInt(), 1);
    QCOMPARE(finished.first().at(1).toInt(), 1);
    QCOMPARE(QDir(dir.path()).entryList({QStringLiteral("shot-edited*")}, QDir::Files),
             QStringList());
  }

  void hiddenIsExcludedUntilAskedFor() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(qputenv("OMASNAP_SCREENSHOT_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENSHOT_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENRECORD_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("XDG_PICTURES_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("XDG_VIDEOS_DIR", dir.path().toUtf8()));

    QImage image(8, 8, QImage::Format_RGB32);
    image.fill(Qt::white);
    const QString path = dir.filePath(QStringLiteral("screenshot-2026-08-31_10-00-00.png"));
    QVERIFY(image.save(path, "PNG"));

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QSignalSpy spy(&model, &CaptureModel::countChanged);
    QVERIFY(spy.wait(5000));

    CaptureFilterModel proxy;
    proxy.setSourceModel(&model);
    QCOMPARE(proxy.count(), 1);

    // Marks are keyed on the canonical path the scanner produced.
    settings.toggleHidden(proxy.pathAt(0));
    QCOMPARE(proxy.count(), 0);

    proxy.setShowHidden(true);
    QCOMPARE(proxy.count(), 1);

    settings.toggleHidden(proxy.pathAt(0));
    proxy.setShowHidden(false);
    QCOMPARE(proxy.count(), 1);
  }

  void marksSurviveARootGoingAway() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       dir.filePath(QStringLiteral("profile")));
    const auto restoreProfile = qScopeGuard([this] {
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
    QMap<QByteArray, QByteArray> environment;
    const auto restoreEnvironment = qScopeGuard([&] {
      for (auto it = environment.cbegin(); it != environment.cend(); ++it) {
        it.value().isNull() ? qunsetenv(it.key().constData())
                            : qputenv(it.key().constData(), it.value());
      }
    });
    for (const char* name : {"OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR", "OMARCHY_SCREENRECORD_DIR",
                             "XDG_PICTURES_DIR", "XDG_VIDEOS_DIR"}) {
      environment.insert(name, qgetenv(name));
      QVERIFY(qputenv(name, dir.filePath(QStringLiteral("automatic")).toUtf8()));
    }

    const QString root = dir.filePath(QStringLiteral("mounted"));
    const QString offline = dir.filePath(QStringLiteral("offline"));
    QVERIFY(QDir().mkpath(root));
    const QString original = root + QStringLiteral("/kept.png");
    const QString backup = dir.filePath(QStringLiteral("offline-backup.json"));
    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(Qt::red);
    QVERIFY(image.save(original, "PNG"));
    {
      AppSettings settings;
      settings.setScanDownloads(false);
      QVERIFY(settings.addLibraryFolder(QUrl::fromLocalFile(root)));
      settings.setFavorite({original}, true);
      settings.setHidden({original}, true);
      settings.setRating({original}, 4);
      settings.setCaption(original, QStringLiteral("Remember offline"));
      CaptureModel model(&settings);
      QTRY_VERIFY_WITH_TIMEOUT(!model.scanning(), 5000);
      QCOMPARE(model.rowCount(), 1);

      // Simulate an unmounted volume, including failed existence checks.
      QVERIFY(QDir().rename(root, offline));
      QVERIFY(!QFileInfo::exists(original));
      model.refresh();
      QTRY_VERIFY_WITH_TIMEOUT(!model.scanning(), 5000);
      QCOMPARE(model.rowCount(), 0);
      QVERIFY(settings.isFavorite(original));
      QVERIFY(settings.isHidden(original));
      QCOMPARE(settings.rating(original), 4);
      QCOMPARE(settings.caption(original), QStringLiteral("Remember offline"));
      QVERIFY(settings.exportOrganization(backup).value(QStringLiteral("ok")).toBool());
    }
    {
      // Reload persisted organization while the volume is still unavailable.
      AppSettings restored;
      CaptureModel model(&restored);
      QTRY_VERIFY_WITH_TIMEOUT(!model.scanning(), 5000);
      QCOMPARE(model.rowCount(), 0);
      QVERIFY(restored.isFavorite(original));
      QVERIFY(restored.isHidden(original));
      QCOMPARE(restored.rating(original), 4);
      QCOMPARE(restored.caption(original), QStringLiteral("Remember offline"));
    }
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                       dir.filePath(QStringLiteral("fresh-profile")));
    QVERIFY(qputenv("XDG_PICTURES_DIR", root.toUtf8()));
    {
      AppSettings restored;
      restored.setScanDownloads(false);
      QVERIFY(restored.markedPaths().isEmpty());
      QVERIFY(restored.importOrganization(backup).value(QStringLiteral("ok")).toBool());
      CaptureModel model(&restored);
      QTRY_VERIFY_WITH_TIMEOUT(!model.scanning(), 5000);
      QCOMPARE(model.rowCount(), 0);
      QVERIFY(restored.isFavorite(original));
      QVERIFY(restored.isHidden(original));
      QCOMPARE(restored.rating(original), 4);
      QCOMPARE(restored.caption(original), QStringLiteral("Remember offline"));

      // Return under a new filename. Recovery needs the preserved identity,
      // since the original path never becomes available to backfill one.
      QVERIFY(QFile::rename(offline + QStringLiteral("/kept.png"),
                            offline + QStringLiteral("/renamed.png")));
      QVERIFY(QDir().rename(offline, root));
      const QString moved = root + QStringLiteral("/renamed.png");
      model.refresh();
      QTRY_VERIFY_WITH_TIMEOUT(!model.scanning(), 5000);
      QCOMPARE(model.rowCount(), 1);
      QVERIFY(!restored.markedPaths().contains(original));
      QVERIFY(model.rowOf(moved) >= 0);
      const CaptureRecord& record = model.recordAt(model.rowOf(moved));
      QVERIFY(record.favorite);
      QVERIFY(record.hidden);
      QCOMPARE(record.rating, 4);
      QCOMPARE(record.caption, QStringLiteral("Remember offline"));
    }
  }

  void scanSkipsTheRecorderTransients() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto touch = [&](const QString& name) {
      QFile file(dir.filePath(name));
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write("x");
    };
    touch(QStringLiteral("screenrecording-2026-09-01_10-00-00.mp4"));
    touch(QStringLiteral("screenrecording-2026-09-01_10-00-00-preview.png"));
    touch(QStringLiteral("screenrecording-2026-09-01_10-00-00-processed.mp4"));

    const auto records =
        CaptureScanner::scan({{dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video}});
    QCOMPARE(records.size(), 1);
    QCOMPARE(records.first().kind, CaptureRecord::Recording);
  }

  void rescanIsADiffNotAReset() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(qputenv("OMASNAP_SCREENSHOT_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENSHOT_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENRECORD_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("XDG_PICTURES_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("XDG_VIDEOS_DIR", dir.path().toUtf8()));

    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(Qt::red);
    QVERIFY(image.save(dir.filePath(QStringLiteral("a.png")), "PNG"));
    QVERIFY(image.save(dir.filePath(QStringLiteral("b.png")), "PNG"));

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QSignalSpy count(&model, &CaptureModel::countChanged);
    QVERIFY(count.wait(5000));
    QCOMPARE(model.rowCount(), 2);

    // One gone, one new: rows are removed and inserted, never reset, so the
    // grid keeps its scroll position and selection across a live update.
    QSignalSpy resets(&model, &QAbstractItemModel::modelReset);
    QSignalSpy inserts(&model, &QAbstractItemModel::rowsInserted);
    QSignalSpy removes(&model, &QAbstractItemModel::rowsRemoved);
    QVERIFY(QFile::remove(dir.filePath(QStringLiteral("a.png"))));
    QVERIFY(image.save(dir.filePath(QStringLiteral("c.png")), "PNG"));
    model.refresh();
    QVERIFY(count.wait(5000));
    QCOMPARE(model.rowCount(), 2);
    QCOMPARE(resets.size(), 0);
    QCOMPARE(inserts.size(), 1);
    QCOMPARE(removes.size(), 1);
    QCOMPARE(model.pathAt(0), dir.filePath(QStringLiteral("c.png")));
  }

  void fragmentedLargeRemovalUsesBoundedReset() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(qputenv("OMASNAP_SCREENSHOT_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENSHOT_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENRECORD_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("XDG_PICTURES_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("XDG_VIDEOS_DIR", dir.path().toUtf8()));

    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(Qt::blue);
    const QString seed = dir.filePath(QStringLiteral("item-000.png"));
    QVERIFY(image.save(seed, "PNG"));
    for (int index = 1; index < 600; ++index) {
      QVERIFY(QFile::copy(
          seed, dir.filePath(QStringLiteral("item-%1.png").arg(index, 3, 10, QLatin1Char('0')))));
    }

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QSignalSpy count(&model, &CaptureModel::countChanged);
    QVERIFY(count.wait(5000));
    QCOMPARE(model.rowCount(), 600);

    CaptureFilterModel proxy;
    proxy.setSourceModel(&model);
    QSignalSpy resets(&model, &QAbstractItemModel::modelReset);
    QSignalSpy removes(&model, &QAbstractItemModel::rowsRemoved);
    QSignalSpy folderChanges(&proxy, &CaptureFilterModel::foldersChanged);
    for (int row = 0; row < model.rowCount(); row += 2) {
      QVERIFY(QFile::remove(model.pathAt(row)));
    }

    count.clear();
    model.refresh();
    QVERIFY(count.wait(5000));
    QCOMPARE(model.rowCount(), 300);
    QCOMPARE(proxy.rowCount(), 300);
    QCOMPARE(resets.size(), 1);
    QCOMPARE(removes.size(), 0);
    QTRY_COMPARE(proxy.folderItemCount(dir.path()), 300);
    QCOMPARE(folderChanges.size(), 1);
  }

  void heldPathsStayOutOfTheLibraryUntilReleased() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(qputenv("OMASNAP_SCREENSHOT_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENSHOT_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENRECORD_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("XDG_PICTURES_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("XDG_VIDEOS_DIR", dir.path().toUtf8()));

    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(Qt::red);
    QVERIFY(image.save(dir.filePath(QStringLiteral("done.png")), "PNG"));

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QSignalSpy count(&model, &CaptureModel::countChanged);
    QVERIFY(count.wait(5000));
    QCOMPARE(model.rowCount(), 1);

    // A transcode's output mid-write: held, so the scan leaves it out.
    const QString partial = dir.filePath(QStringLiteral("done-720p.gif"));
    model.holdPath(partial);
    QFile file(partial);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("x");
    file.close();
    model.refresh();
    QVERIFY(count.wait(5000));
    QCOMPARE(model.rowCount(), 1);
    QCOMPARE(model.rowOf(partial), -1);

    // Released once the tool finishes, and the rescan it schedules brings the
    // finished file in without being told to.
    model.releasePath(partial);
    QTRY_COMPARE_WITH_TIMEOUT(model.rowCount(), 2, 5000);
    QVERIFY(model.rowOf(partial) >= 0);
  }

  void nestedFoldersUpdateWhileTheAppIsOpen() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString album = dir.filePath(QStringLiteral("Trips/Autumn"));
    QVERIFY(QDir().mkpath(album));
    QVERIFY(qputenv("OMASNAP_SCREENSHOT_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENSHOT_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("OMARCHY_SCREENRECORD_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("XDG_PICTURES_DIR", dir.path().toUtf8()));
    QVERIFY(qputenv("XDG_VIDEOS_DIR", dir.path().toUtf8()));

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QSignalSpy count(&model, &CaptureModel::countChanged);
    QVERIFY(count.wait(5000));
    QCOMPARE(model.rowCount(), 0);

    QImage image(8, 8, QImage::Format_RGB32);
    image.fill(Qt::yellow);
    QVERIFY(image.save(QDir(album).filePath(QStringLiteral("new-photo.png")), "PNG"));
    QTRY_COMPARE_WITH_TIMEOUT(model.rowCount(), 1, 5000);
  }

  void uriListIsEncodedAndCrlfTerminated() {
    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    const QString list =
        model.uriList({QStringLiteral("/tmp/a b.png"), QStringLiteral("/tmp/c#d.mp4")});
    QCOMPARE(list, QStringLiteral("file:///tmp/a%20b.png\r\nfile:///tmp/c%23d.mp4\r\n"));
  }

  // --- Actions ----------------------------------------------------------

  void registryKeysOnMedium() {
    ActionRegistry registry(nullptr);
    QCOMPARE(registry.primaryActionFor(true), QStringLiteral("trim"));
    QCOMPARE(registry.primaryActionFor(false), QStringLiteral("matte"));
    QCOMPARE(registry.shortcutFor(QStringLiteral("matte")), QStringLiteral("M"));
    QCOMPARE(registry.shortcutFor(QStringLiteral("hide")), QStringLiteral("Ctrl+H"));
    QVERIFY(registry.shortcutFor(QStringLiteral("missing")).isEmpty());
    // The public single-path overload must dispatch to the path-list overload,
    // not resolve its braced argument back to itself and recurse forever.
    QVERIFY(!registry.run(QStringLiteral("favorite"), QStringLiteral("/tmp/not-a-capture")));

    QStringList moving;
    for (const QVariant& row : registry.actionsFor(true)) {
      moving << row.toMap().value(QStringLiteral("id")).toString();
    }
    QVERIFY(moving.contains(QStringLiteral("play")));
    QVERIFY(moving.contains(QStringLiteral("frame")));
    QVERIFY(moving.contains(QStringLiteral("copy")));
    QVERIFY(moving.contains(QStringLiteral("export")));
    QVERIFY(moving.contains(QStringLiteral("rename")));
    QVERIFY(!moving.contains(QStringLiteral("gif")));
    QVERIFY(!moving.contains(QStringLiteral("shrink")));
    QVERIFY(!moving.contains(QStringLiteral("matte")));
    QVERIFY(!moving.contains(QStringLiteral("ocr")));
    QVERIFY(!moving.contains(QStringLiteral("background")));

    QStringList still;
    QString copyLabel;
    for (const QVariant& row : registry.actionsFor(false)) {
      const QVariantMap values = row.toMap();
      still << values.value(QStringLiteral("id")).toString();
      if (values.value(QStringLiteral("id")).toString() == QStringLiteral("copy")) {
        copyLabel = values.value(QStringLiteral("label")).toString();
      }
    }
    QVERIFY(still.contains(QStringLiteral("background")));
    QVERIFY(still.contains(QStringLiteral("export")));
    QVERIFY(still.contains(QStringLiteral("rename")));
    QVERIFY(!still.contains(QStringLiteral("frame")));
    QVERIFY(!still.contains(QStringLiteral("convert")));
    QCOMPARE(copyLabel, QStringLiteral("Copy image"));

    QStringList documents;
    for (const QVariant& row : registry.actionsForKind(false, true)) {
      documents << row.toMap().value(QStringLiteral("id")).toString();
    }
    QCOMPARE(registry.primaryActionForKind(false, true), QStringLiteral("open-document"));
    QVERIFY(documents.contains(QStringLiteral("open-document")));
    // Until a document viewer is found, Space and Enter keep PDFs in Omaroll.
    QVERIFY(!registry.available(QStringLiteral("open-document")));
    QVERIFY(documents.contains(QStringLiteral("send")));
    QVERIFY(documents.contains(QStringLiteral("rename")));
    QVERIFY(documents.contains(QStringLiteral("trash")));
    QVERIFY(!documents.contains(QStringLiteral("matte")));
    QVERIFY(!documents.contains(QStringLiteral("export")));
    QVERIFY(documents.contains(QStringLiteral("copy")));
  }

  void backgroundActionUsesTheOmarchyHandlerEndToEnd() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray previousPath = qgetenv("PATH");
    const auto restorePath = qScopeGuard([&] { qputenv("PATH", previousPath); });
    const QByteArray previousLog = qgetenv("OMAROLL_TEST_LOG");
    const auto restoreLog = qScopeGuard([&] {
      previousLog.isNull() ? qunsetenv("OMAROLL_TEST_LOG")
                           : qputenv("OMAROLL_TEST_LOG", previousLog);
    });

    QFile handler(dir.filePath(QStringLiteral("omarchy-theme-bg-set")));
    QVERIFY(handler.open(QIODevice::WriteOnly));
    handler.write("#!/bin/sh\nprintf '%s\\n' \"$@\" > \"$OMAROLL_TEST_LOG\"\n");
    handler.close();
    QVERIFY(handler.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                   QFileDevice::ExeOwner));
    QVERIFY(qputenv("PATH", dir.path().toUtf8()));
    const QString logPath = dir.filePath(QStringLiteral("background.log"));
    QVERIFY(qputenv("OMAROLL_TEST_LOG", logPath.toUtf8()));

    const QString imagePath = dir.filePath(QStringLiteral("photo #1.png"));
    QImage image(8, 8, QImage::Format_RGB32);
    image.fill(Qt::blue);
    QVERIFY(image.save(imagePath, "PNG"));

    ActionLauncher launcher;
    QSignalSpy reported(&launcher, &ActionLauncher::reported);
    ActionRegistry registry(&launcher);
    QVERIFY(registry.available(QStringLiteral("background")));
    QVERIFY(registry.appliesTo(QStringLiteral("background"), false));
    QVERIFY(!registry.appliesTo(QStringLiteral("background"), true));
    QVERIFY(registry.run(QStringLiteral("background"), imagePath));
    QCOMPARE(reported.size(), 1);
    QCOMPARE(reported.first().first().toString(), QStringLiteral("Set as current background"));
    // The stub creates the log before printf writes it, so read it afresh
    // until it holds the line.
    const auto logged = [&logPath] {
      QFile log(logPath);
      return log.open(QIODevice::ReadOnly) ? QString::fromUtf8(log.readAll()) : QString();
    };
    QTRY_COMPARE_WITH_TIMEOUT(logged(), imagePath + QLatin1Char('\n'), 1000);

    // A video Omarchy plays as a live background goes the same way, as it is.
    const QString videoPath = dir.filePath(QStringLiteral("clip 'one' #2.MP4"));
    QFile video(videoPath);
    QVERIFY(video.open(QIODevice::WriteOnly));
    video.write("not decoded here");
    video.close();
    QVERIFY(QFile::remove(logPath));
    QVERIFY(registry.appliesToKind(QStringLiteral("background"), true, false, videoPath));
    QVERIFY(registry.run(QStringLiteral("background"), videoPath));
    QTRY_COMPARE_WITH_TIMEOUT(logged(), videoPath + QLatin1Char('\n'), 1000);
    QCOMPARE(reported.size(), 2);
    QCOMPARE(reported.last().first().toString(), QStringLiteral("Set as current background"));
  }

  // Omarchy's shell plays these containers as a background (Commons/Util.qml
  // isVideoPath); any other video would leave a blank desktop.
  void backgroundActionOffersOnlyVideosOmarchyPlays() {
    ActionRegistry registry(nullptr);
    // Listed in the actions and accepted from a key or menu alike.
    const auto offered = [&](const QString& path, bool video, bool document = false) {
      bool listed = false;
      for (const QVariant& row : registry.actionsForKind(video, document, path)) {
        listed = listed || row.toMap().value(QStringLiteral("id")).toString() == QStringLiteral("background");
      }
      const bool applies = registry.appliesToKind(QStringLiteral("background"), video, document, path);
      return listed && applies ? 1 : !listed && !applies ? 0 : -1;
    };
    for (const char* name : {"a.mp4", "a.m4v", "a.mov", "a.webm", "a.mkv", "a.avi", "a.MKV", "a.WebM"}) {
      QVERIFY2(offered(QStringLiteral("/videos/") + QLatin1String(name), true) == 1, name);
    }
    for (const char* name : {"a.ogv", "a.3gp", "a.mpg", "a.wmv", "a.flv", "a.ts", "a.mp4.part", "mp4"}) {
      QVERIFY2(offered(QStringLiteral("/videos/") + QLatin1String(name), true) == 0, name);
    }
    QCOMPARE(offered(QString(), true), 0);
    QCOMPARE(offered(QStringLiteral("/pictures/a.png"), false), 1);
    QCOMPARE(offered(QString(), false), 1);
    QCOMPARE(offered(QStringLiteral("/pictures/a.pdf"), false, true), 0);
  }

  void containingFolderUsesTheDefaultHandlerAndOneDirectoryArgument() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray oldPath = qgetenv("PATH");
    const QByteArray oldLog = qgetenv("OMAROLL_TEST_LOG");
    const auto restore = qScopeGuard([&] {
      qputenv("PATH", oldPath);
      if (oldLog.isNull()) qunsetenv("OMAROLL_TEST_LOG");
      else qputenv("OMAROLL_TEST_LOG", oldLog);
    });
    const QString folder = dir.filePath(QStringLiteral("Photos #1 %20 雪"));
    QVERIFY(QDir().mkpath(folder));
    const QString path = folder + QStringLiteral("/image space.png");
    QImage image(8, 8, QImage::Format_RGB32);
    image.fill(Qt::blue);
    QVERIFY(image.save(path));
    QFile handler(dir.filePath(QStringLiteral("xdg-open")));
    QVERIFY(handler.open(QIODevice::WriteOnly));
    handler.write("#!/bin/sh\nprintf '%s\\n' \"$@\" > \"$OMAROLL_TEST_LOG\"\n");
    handler.close();
    QVERIFY(handler.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    const QString logPath = dir.filePath(QStringLiteral("folder.log"));
    QVERIFY(qputenv("PATH", dir.path().toUtf8()));
    QVERIFY(qputenv("OMAROLL_TEST_LOG", logPath.toUtf8()));
    ActionLauncher launcher(nullptr, QDBusConnection(QString()));
    ActionRegistry registry(&launcher);
    QVERIFY(registry.available(QStringLiteral("files"))); // No Nautilus in PATH.
    QVERIFY(registry.run(QStringLiteral("files"), path));
    // The shell creates the log before printf writes it, so read it afresh
    // until it holds the line.
    const auto logged = [&logPath] {
      QFile log(logPath);
      return log.open(QIODevice::ReadOnly) ? QString::fromUtf8(log.readAll()) : QString();
    };
    QTRY_COMPARE(logged(), folder + QLatin1Char('\n'));
  }

  void fileActionPromptsRejectReplacementAndInPlaceChanges_data() {
    QTest::addColumn<bool>("replace");
    QTest::newRow("atomic-replacement") << true;
    QTest::newRow("in-place-edit") << false;
  }

  void fileActionPromptsRejectReplacementAndInPlaceChanges() {
    QFETCH(bool, replace);
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("entry.png"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("original");
    file.close();
    ActionLauncher launcher;
    const QVariantMap target = launcher.captureFileAction(path);
    QVERIFY(!target.isEmpty());
    if (replace) {
      QVERIFY(QFile::rename(path, dir.filePath(QStringLiteral("old.png"))));
    }
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write("replacement");
    file.close();
    QSignalSpy failed(&launcher, &ActionLauncher::failed);
    QVERIFY(!launcher.moveCapturedToTrash(target));
    QCOMPARE(failed.size(), 1);
    const QVariantMap renamed = launcher.renameCapturedFile(target, QStringLiteral("renamed"));
    QVERIFY(!renamed.value(QStringLiteral("ok")).toBool());
    QVERIFY(renamed.value(QStringLiteral("error")).toString().contains(QStringLiteral("changed")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArray("replacement"));
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("renamed.png"))));
  }

  void capturedActionsOperateOnTheSymlinkEntry() {
    QTemporaryDir dir;
    const QString media = dir.filePath(QStringLiteral("original.png"));
    const QString alias = dir.filePath(QStringLiteral("alias.jpg"));
    QFile original(media);
    QVERIFY(original.open(QIODevice::WriteOnly));
    original.write("original");
    original.close();
    QVERIFY(QFile::link(media, alias));
    ActionLauncher launcher;
    const QVariantMap target = launcher.captureFileAction(alias, media);
    QVERIFY(!target.isEmpty());
    const QVariantMap renamed = launcher.renameCapturedFile(target, QStringLiteral("renamed"));
    QVERIFY(renamed.value(QStringLiteral("ok")).toBool());
    const QString newAlias = dir.filePath(QStringLiteral("renamed.jpg"));
    QVERIFY(QFileInfo(newAlias).isSymLink());
    QCOMPARE(QFileInfo(newAlias).canonicalFilePath(), media);
    QVERIFY(QFileInfo::exists(media));
    QVERIFY(launcher.moveCapturedToTrash(launcher.captureFileAction(newAlias, media)));
    QVERIFY(!QFileInfo(newAlias).isSymLink());
    QVERIFY(original.open(QIODevice::ReadOnly));
    QCOMPARE(original.readAll(), QByteArray("original"));
  }

  void duplicateCleanupRechecksContentAndPromptVersions_data() {
    QTest::addColumn<QString>("change");
    for (const QString& change : {QStringLiteral("none"), QStringLiteral("copy-replaced"),
                                 QStringLiteral("copy-edited-preserving-stamp"), QStringLiteral("keep-edited")}) {
      QTest::newRow(qPrintable(change)) << change;
    }
  }

  void duplicateCleanupRechecksContentAndPromptVersions() {
    QFETCH(QString, change);
    QTemporaryDir dir;
    const QString kept = dir.filePath(QStringLiteral("kept.png"));
    const QString copy = dir.filePath(QStringLiteral("copy.png"));
    for (const QString& path : {kept, copy}) {
      QFile file(path);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write("same bytes");
    }
    ActionLauncher launcher;
    const QVariantMap keepTarget = launcher.captureFileAction(kept);
    const QVariantMap copyTarget = launcher.captureFileAction(copy);
    if (change != QStringLiteral("none")) {
      const QString changed = change == QStringLiteral("keep-edited") ? kept : copy;
      struct stat before {};
      QVERIFY(::stat(QFile::encodeName(changed).constData(), &before) == 0);
      if (change == QStringLiteral("copy-replaced")) {
        QVERIFY(QFile::rename(copy, dir.filePath(QStringLiteral("old.png"))));
      }
      QFile file(changed);
      QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
      file.write("new! bytes"); // same size, different content
      file.close();
      const timespec times[] = {before.st_atim, before.st_mtim};
      QVERIFY(::utimensat(AT_FDCWD, QFile::encodeName(changed).constData(), times, 0) == 0);
    }
    QSignalSpy finished(&launcher, &ActionLauncher::duplicateCleanupFinished);
    launcher.moveDuplicateCopiesToTrash(keepTarget, {copyTarget});
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 5000);
    const bool unchanged = change == QStringLiteral("none");
    QCOMPARE(finished.first().at(0).toInt(), unchanged ? 1 : 0);
    QCOMPARE(finished.first().at(1).toStringList(), unchanged ? QStringList() : QStringList{copy});
    QCOMPARE(QFileInfo::exists(copy), !unchanged);
    QVERIFY(QFileInfo::exists(kept));
  }

  void renamePreservesTheExtensionAndMovesLibraryState() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString original = dir.filePath(QStringLiteral("capture #1.PNG"));
    QImage image(8, 8, QImage::Format_RGB32);
    image.fill(Qt::cyan);
    QVERIFY(image.save(original, "PNG"));
    const QString occupied = dir.filePath(QStringLiteral("occupied.PNG"));
    QVERIFY(image.save(occupied, "PNG"));

    const QString album = QStringLiteral("Rename test");
    AppSettings settings;
    settings.deleteAlbum(album);
    QVERIFY(settings.createAlbum(album));
    QVERIFY(settings.addToAlbum(album, {original}));
    settings.toggleFavorite(original);
    settings.toggleHidden(original);
    settings.setRating({original}, 4);
    QCOMPARE(settings.rating(original), 4);
    QCOMPARE(settings.ratedCount(), 1);

    settings.setCaption(original, QStringLiteral("  Boarding pass  "));
    QCOMPARE(settings.caption(original), QStringLiteral("Boarding pass"));

    ActionLauncher launcher;
    QVERIFY(!launcher.renameFile(original, QString()).value(QStringLiteral("ok")).toBool());
    QVERIFY(!launcher.renameFile(original, QStringLiteral("bad/name"))
                 .value(QStringLiteral("ok"))
                 .toBool());
    const QVariantMap collision = launcher.renameFile(original, QStringLiteral("occupied"));
    QVERIFY(!collision.value(QStringLiteral("ok")).toBool());
    QCOMPARE(collision.value(QStringLiteral("error")).toString(),
             QStringLiteral("A file with that name already exists"));

    const QVariantMap renamed = launcher.renameFile(original, QStringLiteral("useful name"));
    QVERIFY(renamed.value(QStringLiteral("ok")).toBool());
    const QString newPath = dir.filePath(QStringLiteral("useful name.PNG"));
    QCOMPARE(renamed.value(QStringLiteral("path")).toString(), newPath);
    QCOMPARE(renamed.value(QStringLiteral("fileName")).toString(),
             QStringLiteral("useful name.PNG"));
    QVERIFY(!QFileInfo::exists(original));
    QVERIFY(QFileInfo::exists(newPath));

    settings.relocatePath(original, newPath);
    QVERIFY(settings.isFavorite(newPath));
    QVERIFY(settings.isHidden(newPath));
    QCOMPARE(settings.rating(newPath), 4);
    QCOMPARE(settings.rating(original), 0);

    QCOMPARE(settings.caption(newPath), QStringLiteral("Boarding pass"));
    QVERIFY(settings.caption(original).isEmpty());
    QCOMPARE(settings.albumPaths(album), QStringList {newPath});
    AppSettings restored;
    QVERIFY(restored.isFavorite(newPath));
    QVERIFY(restored.isHidden(newPath));
    QCOMPARE(restored.rating(newPath), 4);
    QCOMPARE(restored.albumPaths(album), QStringList {newPath});

    // Out-of-range stars clamp, and zero forgets the entry entirely.
    settings.setRating({newPath}, 9);
    QCOMPARE(settings.rating(newPath), 5);
    settings.setRating({newPath}, 0);
    QCOMPARE(settings.rating(newPath), 0);
    QCOMPARE(settings.ratedCount(), 0);
    QVERIFY(!settings.markedPaths().contains(newPath) || settings.isFavorite(newPath));


    QCOMPARE(restored.caption(newPath), QStringLiteral("Boarding pass"));
    QCOMPARE(restored.albumPaths(album), QStringList {newPath});

    settings.setCaption(newPath, QString());
    QVERIFY(settings.caption(newPath).isEmpty());
    settings.toggleFavorite(newPath);
    settings.toggleHidden(newPath);
    settings.deleteAlbum(album);
  }

  void pictureExportRouting_data() {
    QTest::addColumn<int>("orientation");
    QTest::addColumn<QColorSpace>("space");
    QTest::addColumn<bool>("native");
    QTest::newRow("untagged-helper") << 1 << QColorSpace() << false;
    QTest::newRow("srgb-helper") << 1 << QColorSpace(QColorSpace::SRgb) << false;
    QTest::newRow("orientation-native") << 6 << QColorSpace() << true;
    QTest::newRow("p3-native") << 1 << QColorSpace(QColorSpace::DisplayP3) << true;
    QTest::newRow("orientation-p3-native") << 6 << QColorSpace(QColorSpace::DisplayP3) << true;
  }

  void pictureExportRouting() {
    QFETCH(int, orientation);
    QFETCH(QColorSpace, space);
    QFETCH(bool, native);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("picture #1.jpg"));
    const QString output = dir.filePath(QStringLiteral("picture #1-low.png"));
    QImage image(40, 20, QImage::Format_RGB32);
    image.fill(Qt::green);
    image.setColorSpace(space);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    QVERIFY(buffer.open(QIODevice::WriteOnly));
    QVERIFY(image.save(&buffer, "JPG", 95));
    QFile sourceFile(source);
    QVERIFY(sourceFile.open(QIODevice::WriteOnly));
    sourceFile.write(withExifOrientation(bytes, orientation));
    sourceFile.close();

    QFile helper(dir.filePath(QStringLiteral("omarchy-transcode")));
    QVERIFY(helper.open(QIODevice::WriteOnly));
    helper.write("#!/bin/sh\nprintf '%s\\n' \"$@\" > \"$1.arguments\"\n"
                 "cp -- \"$1\" \"${1%.*}-$3.$2\"\n");
    helper.close();
    QVERIFY(helper.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    QFile clipboard(dir.filePath(QStringLiteral("wl-copy")));
    QVERIFY(clipboard.open(QIODevice::WriteOnly));
    clipboard.write("#!/bin/sh\ncat >/dev/null\n");
    clipboard.close();
    QVERIFY(clipboard.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    const QByteArray previousPath = qgetenv("PATH");
    const auto restore = qScopeGuard([&] { qputenv("PATH", previousPath); });
    qputenv("PATH", dir.path().toUtf8() + ':' + previousPath);

    ActionLauncher launcher;
    ActionRegistry registry(&launcher);
    QSignalSpy pending(&launcher, &ActionLauncher::outputPending);
    QSignalSpy settled(&launcher, &ActionLauncher::outputSettled);
    QSignalSpy reported(&launcher, &ActionLauncher::reported);
    QSignalSpy failed(&launcher, &ActionLauncher::failed);
    QVERIFY(registry.runBatchWith(QStringLiteral("export"),
        {{QStringLiteral("format"), QStringLiteral("png")},
         {QStringLiteral("resolution"), QStringLiteral("low")}}, {source}));
    QTRY_COMPARE_WITH_TIMEOUT(settled.size(), 1, 5000);
    QCOMPARE(pending.size(), 1);
    QCOMPARE(pending.first().first().toString(), output);
    QCOMPARE(settled.first().first().toString(), output);
    QVERIFY(settled.first().at(1).toBool());
    QVERIFY(failed.isEmpty());
    QVERIFY(reported.contains({QStringLiteral("Making picture #1-low.png")}));
    QVERIFY(reported.contains({QStringLiteral("Saved picture #1-low.png beside the original")}));
    QCOMPARE(QFileInfo::exists(source + QStringLiteral(".arguments")), !native);
    if (!native) {
      QFile arguments(source + QStringLiteral(".arguments"));
      QVERIFY(arguments.open(QIODevice::ReadOnly));
      QCOMPARE(arguments.readAll(), source.toUtf8() + "\npng\nlow\n");
    } else {
      QImageReader reader(output);
      QCOMPARE(reader.transformation(), QImageIOHandler::Transformations(QImageIOHandler::TransformationNone));
      const QImage copy = reader.read();
      QCOMPARE(copy.size(), orientation == 6 ? QSize(20, 40) : QSize(40, 20));
      QCOMPARE(copy.colorSpace(), space);
    }
  }

  void pictureExportsBakeOrientationAndKeepProfiles() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("oriented # P3.jpg"));
    QImage image(40, 20, QImage::Format_RGB32);
    image.fill(QColor(30, 90, 140));
    image.setColorSpace(QColorSpace::DisplayP3);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    QVERIFY(buffer.open(QIODevice::WriteOnly));
    QVERIFY(image.save(&buffer, "JPG", 95));
    QFile file(source);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(withExifOrientation(bytes, 6));
    file.close();

    ActionLauncher launcher;
    ActionRegistry registry(&launcher);
    QSignalSpy settled(&launcher, &ActionLauncher::outputSettled);
    for (const QString& format : {QStringLiteral("png"), QStringLiteral("jpg")}) {
      QVERIFY(registry.runBatchWith(QStringLiteral("export"),
          {{QStringLiteral("format"), format}, {QStringLiteral("resolution"), QStringLiteral("low")}},
          {source}));
      QTRY_COMPARE_WITH_TIMEOUT(settled.size(), format == QStringLiteral("png") ? 1 : 2, 5000);
      QVERIFY(settled.last().at(1).toBool());
      QImageReader reader(settled.last().first().toString());
      QCOMPARE(reader.transformation(), QImageIOHandler::Transformations(QImageIOHandler::TransformationNone));
      const QImage copy = reader.read();
      QCOMPARE(copy.size(), QSize(20, 40));
      QCOMPARE(copy.colorSpace(), QColorSpace(QColorSpace::DisplayP3));
    }
    const QString large = dir.filePath(QStringLiteral("large.png"));
    image = QImage(1400, 700, QImage::Format_RGB32);
    image.fill(Qt::green);
    image.setColorSpace(QColorSpace::DisplayP3);
    QVERIFY(image.save(large));
    QVERIFY(registry.runBatchWith(QStringLiteral("export"),
        {{QStringLiteral("format"), QStringLiteral("png")},
         {QStringLiteral("resolution"), QStringLiteral("low")}}, {large}));
    QTRY_COMPARE_WITH_TIMEOUT(settled.size(), 3, 5000);
    const QImage reduced(settled.last().first().toString());
    QCOMPARE(reduced.size(), QSize(1080, 540));
    QCOMPARE(reduced.colorSpace(), image.colorSpace());
  }

  void animationDetectionDistinguishesStillWebp() {
    ImageEditor editor;
    QVERIFY(editor.isAnimated(QFINDTESTDATA("fixtures/viewer/animated.gif")));
    QVERIFY(editor.isAnimated(QFINDTESTDATA("fixtures/viewer/animated.webp")));
    QTemporaryDir dir;
    QImage still(24, 16, QImage::Format_RGB32);
    still.fill(Qt::red);
    const QString path = dir.filePath(QStringLiteral("still.webp"));
    QVERIFY(still.save(path));
    QVERIFY(!editor.isAnimated(path));
  }

  void taildropReportsCompletionAndFailure_data() {
    QTest::addColumn<int>("code");
    QTest::addColumn<bool>("houseHelper");
    QTest::newRow("helper-success") << 0 << true;
    QTest::newRow("helper-failed") << 1 << true;
    QTest::newRow("helper-failed-start") << 2 << true;
    QTest::newRow("direct-success") << 0 << false;
    QTest::newRow("direct-failed") << 1 << false;
    QTest::newRow("direct-failed-start") << 2 << false;
  }

  void taildropReportsCompletionAndFailure() {
    QFETCH(int, code);
    QFETCH(bool, houseHelper);
    QTemporaryDir dir;
    const QByteArray previousPath = qgetenv("PATH");
    const auto restore = qScopeGuard([&] { qputenv("PATH", previousPath); });
    QFile helper(dir.filePath(houseHelper ? QStringLiteral("omarchy-tailscale-send") : QStringLiteral("tailscale")));
    QVERIFY(helper.open(QIODevice::WriteOnly));
    helper.write(code == 2 ? "#!/missing/interpreter\n" :
                 code == 1 ? "#!/bin/sh\necho peer-unreachable >&2\nexit 1\n" : "#!/bin/sh\nexit 0\n");
    helper.close();
    QVERIFY(helper.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    QVERIFY(qputenv("PATH", dir.path().toUtf8()));
    ActionLauncher launcher;
    ActionRegistry registry(&launcher);
    QSignalSpy failed(&launcher, &ActionLauncher::failed);
    QSignalSpy reported(&launcher, &ActionLauncher::reported);
    QVERIFY(registry.runBatchWith(QStringLiteral("tailscale"),
        {{QStringLiteral("machine"), QStringLiteral("laptop")}}, {QStringLiteral("/tmp/disposable.png")}));
    if (code == 0) {
      QTRY_COMPARE_WITH_TIMEOUT(reported.size(), 1, 3000);
      QVERIFY(reported.first().first().toString().contains(QStringLiteral("Sent files")));
      QCOMPARE(failed.size(), 0);
    } else {
      QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 1, 3000);
      QCOMPARE(reported.size(), 0);
      if (code == 1) QVERIFY(failed.first().first().toString().contains(QStringLiteral("peer-unreachable")));
    }
    QVERIFY(QFile::remove(helper.fileName()));
    QVERIFY(!registry.runBatchWith(QStringLiteral("tailscale"),
        {{QStringLiteral("machine"), QStringLiteral("laptop")}}, {QStringLiteral("/tmp/disposable.png")}));
  }

  void matteConvertsTaggedPixelsToSrgb() {
    QTemporaryDir dir;
    QImage source(100, 60, QImage::Format_RGB32);
    source.fill(QColor(150, 70, 90));
    source.setColorSpace(QColorSpace::DisplayP3);
    const QImage converted = source.convertedToColorSpace(QColorSpace::SRgb);
    for (int matte = 0; matte < MatteComposer::MatteCount; ++matte) {
      const QImage result = MatteComposer::compose(source, static_cast<MatteComposer::Matte>(matte),
                                                  MatteComposer::Original, 0.07);
      QCOMPARE(result.colorSpace(), matte == MatteComposer::None ? source.colorSpace()
                                                                : QColorSpace(QColorSpace::SRgb));
      QCOMPARE(result.pixelColor(result.width() / 2, result.height() / 2),
               matte == MatteComposer::None ? source.pixelColor(50, 30) : converted.pixelColor(50, 30));
      const QString path = dir.filePath(QString::number(matte) + QStringLiteral(".png"));
      QVERIFY(result.save(path));
      QCOMPARE(QImage(path).colorSpace(), result.colorSpace());
    }
  }

  void currentVideoFrameIsSavedAtTheChosenPosition() {
    const QString ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (ffmpeg.isEmpty()) {
      QSKIP("ffmpeg is not installed");
    }

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString video = dir.filePath(QStringLiteral("short clip.mp4"));
    QProcess encoder;
    encoder.start(ffmpeg, {QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"),
                           QStringLiteral("error"), QStringLiteral("-f"), QStringLiteral("lavfi"),
                           QStringLiteral("-i"), QStringLiteral("color=c=red:s=160x90:d=1:r=10"),
                           QStringLiteral("-c:v"), QStringLiteral("libx264"),
                           QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"), video});
    QVERIFY(encoder.waitForFinished(10000));
    QCOMPARE(encoder.exitStatus(), QProcess::NormalExit);
    QCOMPARE(encoder.exitCode(), 0);

    ActionLauncher launcher;
    QSignalSpy settled(&launcher, &ActionLauncher::outputSettled);
    ActionRegistry registry(&launcher);
    QVERIFY(registry.runBatchWith(QStringLiteral("frame"),
                                  {{QStringLiteral("seek"), QStringLiteral("0.500")},
                                   {QStringLiteral("frame"), QStringLiteral("00m00s500")}},
                                  {video}));
    QTRY_COMPARE_WITH_TIMEOUT(settled.size(), 1, 5000);
    QVERIFY(settled.first().at(1).toBool());

    const QString output = dir.filePath(QStringLiteral("short clip-frame-00m00s500.png"));
    QCOMPARE(settled.first().at(0).toString(), output);
    const QImage frame(output);
    QVERIFY(!frame.isNull());
    QCOMPARE(frame.size(), QSize(160, 90));
    QVERIFY(QFileInfo(video).exists());
  }

  void clipboardFailuresAreReportedAndSecretsStayOutOfHistory() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray previousPath = qgetenv("PATH");
    const auto restorePath = qScopeGuard([&] { qputenv("PATH", previousPath); });

    const auto script = [&](const QString& name, const QByteArray& body) {
      QFile file(dir.filePath(name));
      if (!file.open(QIODevice::WriteOnly)) {
        return false;
      }
      file.write("#!/bin/sh\n");
      file.write(body);
      file.close();
      return file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                 QFileDevice::ExeOwner);
    };
    QVERIFY(script(QStringLiteral("wl-copy"), "exit 1\n"));
    QVERIFY(script(QStringLiteral("zbarimg"), "printf 'otpauth://private'\n"));
    QVERIFY(script(QStringLiteral("omarchy-menu-share"),
                   "printf '%s\\n' \"$@\" > \"$OMAROLL_TEST_LOG\"\n"));
    QVERIFY(qputenv("PATH", dir.path().toUtf8()));
    const QString logPath = dir.filePath(QStringLiteral("arguments.log"));
    const QByteArray previousLog = qgetenv("OMAROLL_TEST_LOG");
    const auto restoreLog = qScopeGuard([&] {
      previousLog.isNull() ? qunsetenv("OMAROLL_TEST_LOG")
                           : qputenv("OMAROLL_TEST_LOG", previousLog);
    });
    QVERIFY(qputenv("OMAROLL_TEST_LOG", logPath.toUtf8()));

    const QString imagePath = dir.filePath(QStringLiteral("capture.png"));
    QImage image(8, 8, QImage::Format_RGB32);
    image.fill(Qt::cyan);
    QVERIFY(image.save(imagePath, "PNG"));

    ActionLauncher launcher;
    QSignalSpy failed(&launcher, &ActionLauncher::failed);
    QSignalSpy reported(&launcher, &ActionLauncher::reported);
    QVERIFY(launcher.copyFile(imagePath)); // accepted, not yet copied
    QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 1, 3000);
    QCOMPARE(reported.size(), 0);

    failed.clear();
    QGuiApplication::clipboard()->setText(QStringLiteral("unchanged"));
    ActionRegistry registry(&launcher);
    QVERIFY(registry.run(QStringLiteral("qr"), imagePath));
    QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 1, 1000);
    QCOMPARE(reported.size(), 0);
    QCOMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("unchanged"));

    const QStringList paths = {QStringLiteral("/tmp/first capture.png"),
                               QStringLiteral("/tmp/second # capture.mp4")};
    QVERIFY(registry.runBatch(QStringLiteral("send"), paths));
    const auto readLog = [&] {
      QFile log(logPath);
      return log.open(QIODevice::ReadOnly) ? QString::fromUtf8(log.readAll()) : QString();
    };
    QTRY_COMPARE_WITH_TIMEOUT(readLog(),
        QStringLiteral("file\n/tmp/first capture.png\n/tmp/second # capture.mp4\n"), 1000);
  }

  void trackedRunsReportSettleAndKeepNonemptyOutputAfterFailure() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    ActionLauncher launcher;
    QSignalSpy failed(&launcher, &ActionLauncher::failed);
    QSignalSpy reported(&launcher, &ActionLauncher::reported);
    QSignalSpy pending(&launcher, &ActionLauncher::outputPending);
    QSignalSpy settled(&launcher, &ActionLauncher::outputSettled);

    // Success: pending while the tool runs, settled saved, and the user is
    // told where the file went.
    const QString saved = dir.filePath(QStringLiteral("clip-720p.gif"));
    QVERIFY(launcher.runTracked(
        QStringLiteral("sh"),
        {QStringLiteral("-c"), QStringLiteral("printf data > '%1'").arg(saved)}, {}, saved));
    QVERIFY(launcher.isPending(saved));
    QCOMPARE(pending.size(), 1);
    QVERIFY(reported.last().at(0).toString().contains(QStringLiteral("Making clip-720p.gif")));
    QTRY_COMPARE_WITH_TIMEOUT(settled.size(), 1, 3000);
    QCOMPARE(settled.last().at(0).toString(), saved);
    QCOMPARE(settled.last().at(1).toBool(), true);
    QVERIFY(!launcher.isPending(saved));
    QVERIFY(reported.last().at(0).toString().contains(
        QStringLiteral("Saved clip-720p.gif beside the original")));
    QCOMPARE(failed.size(), 0);

    // While a run is in flight, asking again says so rather than lying that
    // the partial file means the job is already done.
    const QString source = dir.filePath(QStringLiteral("screenrecording-2026-09-01_10-00-00.mp4"));
    const QString busy =
        dir.filePath(QStringLiteral("screenrecording-2026-09-01_10-00-00-720p.gif"));
    QVERIFY(launcher.runTracked(
        QStringLiteral("sh"),
        {QStringLiteral("-c"), QStringLiteral("sleep 0.3 && printf data > '%1'").arg(busy)}, {},
        busy));
    ActionRegistry registry(&launcher);
    QVERIFY(registry.run(QStringLiteral("gif"), source));
    QVERIFY(reported.last().at(0).toString().contains(QStringLiteral("Still working on")));
    QTRY_COMPARE_WITH_TIMEOUT(settled.size(), 2, 3000);
    QCOMPARE(settled.last().at(1).toBool(), true);

    // Failure after writing: retain the output for review and report the
    // tool's last words rather than a bare exit code.
    const QString broken = dir.filePath(QStringLiteral("clip-1080p.mp4"));
    QVERIFY(launcher.runTracked(
        QStringLiteral("sh"),
        {QStringLiteral("-c"),
         QStringLiteral("printf junk > '%1'; echo boom >&2; exit 1").arg(broken)},
        {}, broken));
    QTRY_COMPARE_WITH_TIMEOUT(settled.size(), 3, 3000);
    QCOMPARE(settled.last().at(1).toBool(), false);
    QVERIFY(QFileInfo::exists(broken));
    QVERIFY(failed.last().at(0).toString().contains(QStringLiteral("Kept clip-1080p.mp4")));
    QVERIFY(failed.last().at(0).toString().contains(QStringLiteral("boom")));
  }

  void completedMediaSurvivesAncillaryHelperFailure() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString fixture = dir.filePath(QStringLiteral("source.png"));
    const QString output = dir.filePath(QStringLiteral("copy.png"));
    QImage image(20, 16, QImage::Format_RGB32);
    image.fill(Qt::green);
    QVERIFY(image.save(fixture));
    ActionLauncher launcher;
    QSignalSpy settled(&launcher, &ActionLauncher::outputSettled);
    QSignalSpy failed(&launcher, &ActionLauncher::failed);
    QVERIFY(launcher.runTracked(QStringLiteral("sh"),
      {QStringLiteral("-c"), QStringLiteral("cp \"$1\" \"$2\"; echo clipboard-failed >&2; exit 1"),
       QStringLiteral("helper"), fixture, output}, {}, output));
    QTRY_COMPARE_WITH_TIMEOUT(settled.size(), 1, 3000);
    QVERIFY(!settled.first().at(1).toBool());
    QCOMPARE(QImage(output), image);
    QVERIFY(failed.first().first().toString().contains(QStringLiteral("clipboard-failed")));
    QVERIFY(failed.first().first().toString().contains(QStringLiteral("Kept copy.png")));
  }

  void exportCollisionsAreRevealedOrTrashed_data() {
    QTest::addColumn<QByteArray>("contents");
    QTest::addColumn<QString>("action");
    QTest::addColumn<QByteArray>("probe");
    QTest::addColumn<bool>("complete");
    QTest::newRow("empty-video") << QByteArray() << QStringLiteral("shrink") << QByteArray("exit 0") << false;
    QTest::newRow("malformed-video") << QByteArray("recoverable video") << QStringLiteral("shrink") << QByteArray("exit 1") << false;
    QTest::newRow("malformed-jpeg") << QByteArray("recoverable jpeg") << QStringLiteral("convert") << QByteArray("exit 1") << false;
    QTest::newRow("probe-warning") << QByteArray("output with diagnostics") << QStringLiteral("shrink") << QByteArray("echo warning >&2; exit 0") << false;
    QTest::newRow("complete-video") << QByteArray("complete video") << QStringLiteral("shrink") << QByteArray("exit 0") << true;
    QTest::newRow("complete-jpeg") << QByteArray("complete jpeg") << QStringLiteral("convert") << QByteArray("exit 0") << true;
    QTest::newRow("missing-probe") << QByteArray("trust existing") << QStringLiteral("shrink") << QByteArray() << true;
    QTest::newRow("failed-probe-start") << QByteArray("trust existing") << QStringLiteral("shrink") << QByteArray("bad-interpreter") << true;
    QTest::newRow("timed-out-probe") << QByteArray("trust existing") << QStringLiteral("shrink") << QByteArray("exec /bin/sleep 10") << true;
    QTest::newRow("killed-probe") << QByteArray("trust existing") << QStringLiteral("shrink") << QByteArray("kill -KILL $$") << true;
  }

  void exportCollisionsAreRevealedOrTrashed() {
    QFETCH(QByteArray, contents);
    QFETCH(QString, action);
    QFETCH(QByteArray, probe);
    QFETCH(bool, complete);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray previousPath = qgetenv("PATH");
    const auto restore = qScopeGuard([&] { qputenv("PATH", previousPath); });
    const bool jpeg = action == QStringLiteral("convert");
    const QString source = dir.filePath(jpeg ? QStringLiteral("photo.png") : QStringLiteral("clip.mp4"));
    const QString output = dir.filePath(jpeg ? QStringLiteral("photo-medium.jpg") : QStringLiteral("clip-1080p.mp4"));
    QFile helper(dir.filePath(QStringLiteral("omarchy-transcode")));
    QVERIFY(helper.open(QIODevice::WriteOnly));
    helper.write("#!/bin/sh\nprintf exported > '");
    helper.write(output.toUtf8());
    helper.write("'\n");
    helper.close();
    QVERIFY(helper.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    if (!probe.isEmpty()) {
      QFile file(dir.filePath(QStringLiteral("ffprobe")));
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write(probe == "bad-interpreter" ? "#!/missing-interpreter\n" : "#!/bin/sh\n" + probe + '\n');
      file.close();
      QVERIFY(file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    }
    QVERIFY(qputenv("PATH", dir.path().toUtf8()));
    QFile file(output);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(contents), contents.size());
    file.close();
    const QDir trash(m_scratch.filePath(QStringLiteral("data/Trash/files")));
    const QStringList before = trash.entryList(QDir::Files);
    ActionLauncher launcher;
    ActionRegistry registry(&launcher);
    QSignalSpy failed(&launcher, &ActionLauncher::failed);
    QSignalSpy pending(&launcher, &ActionLauncher::outputPending);
    QSignalSpy settled(&launcher, &ActionLauncher::outputSettled);
    QSignalSpy revealed(&launcher, &ActionLauncher::outputAlreadyDone);
    QSignalSpy reported(&launcher, &ActionLauncher::reported);
    QVERIFY(registry.run(action, source));
    if (complete) {
      QTRY_COMPARE(revealed.size(), 1);
      QCOMPARE(revealed.first().first().toString(), output);
      QCOMPARE(pending.size(), 0);
      QVERIFY(file.open(QIODevice::ReadOnly));
      QCOMPARE(file.readAll(), contents);
      QCOMPARE(trash.entryList(QDir::Files), before);
      // The direct launcher also reveals an existing output without a new run.
      QVERIFY(launcher.runTracked(QStringLiteral("missing-helper"), {}, {}, output));
      QCOMPARE(revealed.size(), 2);
    } else {
      QTRY_COMPARE(settled.size(), 1);
      QCOMPARE(pending.size(), 1);
      QCOMPARE(revealed.size(), 0);
      QCOMPARE(settled.first().at(1).toBool(), true);
      QStringList added = trash.entryList(QDir::Files);
      for (const QString& name : before) added.removeAll(name);
      QCOMPARE(added.size(), 1);
      QFile recoverable(trash.filePath(added.first()));
      QVERIFY(recoverable.open(QIODevice::ReadOnly));
      QCOMPARE(recoverable.readAll(), contents);
      QVERIFY(file.open(QIODevice::ReadOnly));
      QCOMPARE(file.readAll(), QByteArray("exported"));
      QVERIFY(reported.first().first().toString().contains(QStringLiteral("Moved incomplete")));
    }
    QCOMPARE(failed.size(), 0);
  }

  void exportDoesNotLaunchWhenTrashFails() {
    QTemporaryDir dir;
    const QByteArray previousDataHome = qgetenv("XDG_DATA_HOME");
    const auto restore = qScopeGuard([&] { qputenv("XDG_DATA_HOME", previousDataHome); });
    QVERIFY(qputenv("XDG_DATA_HOME", "/proc/omaroll-test-no-trash"));
    const QString output = dir.filePath(QStringLiteral("clip-1080p.mp4"));
    QFile file(output);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.close();
    ActionLauncher launcher;
    ActionRegistry registry(&launcher);
    QSignalSpy failed(&launcher, &ActionLauncher::failed);
    QSignalSpy pending(&launcher, &ActionLauncher::outputPending);
    QVERIFY(!registry.run(QStringLiteral("shrink"), dir.filePath(QStringLiteral("clip.mp4"))));
    QCOMPARE(failed.size(), 1);
    QVERIFY(failed.first().first().toString().contains(QStringLiteral("Trash")));
    QCOMPARE(pending.size(), 0);
    QVERIFY(QFileInfo::exists(output));
    QCOMPARE(QFileInfo(output).size(), 0);
  }

  void exportSymlinksRemainUntouched_data() {
    QTest::addColumn<bool>("dangling");
    QTest::newRow("existing-target") << false;
    QTest::newRow("missing-target") << true;
  }

  void exportSymlinksRemainUntouched() {
    QFETCH(bool, dangling);
    QTemporaryDir dir;
    const QString target = dir.filePath(QStringLiteral("target"));
    if (!dangling) {
      QFile file(target);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write("keep target");
    }
    const QString output = dir.filePath(QStringLiteral("clip-1080p.mp4"));
    QVERIFY(QFile::link(target, output));
    ActionLauncher launcher;
    ActionRegistry registry(&launcher);
    QSignalSpy failed(&launcher, &ActionLauncher::failed);
    QSignalSpy pending(&launcher, &ActionLauncher::outputPending);
    QVERIFY(!registry.run(QStringLiteral("shrink"), dir.filePath(QStringLiteral("clip.mp4"))));
    QVERIFY(!launcher.runTracked(QStringLiteral("sh"), {}, {}, output));
    QCOMPARE(failed.size(), 2);
    QCOMPARE(pending.size(), 0);
    QVERIFY(QFileInfo(output).isSymLink());
    QCOMPARE(QFileInfo(output).symLinkTarget(), target);
    if (!dangling) {
      QFile file(target);
      QVERIFY(file.open(QIODevice::ReadOnly));
      QCOMPARE(file.readAll(), QByteArray("keep target"));
    }
  }

  void exportProbeRejectsAChangedOutput() {
    QTemporaryDir dir;
    const QByteArray previousPath = qgetenv("PATH");
    const auto restore = qScopeGuard([&] { qputenv("PATH", previousPath); });
    const QString output = dir.filePath(QStringLiteral("clip-1080p.mp4"));
    QFile file(output);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("incomplete");
    file.close();
    QFile probe(dir.filePath(QStringLiteral("ffprobe")));
    QVERIFY(probe.open(QIODevice::WriteOnly));
    probe.write("#!/bin/sh\n/bin/sleep 0.3\nexit 1\n");
    probe.close();
    QVERIFY(probe.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    QVERIFY(qputenv("PATH", dir.path().toUtf8()));
    ActionLauncher launcher;
    ActionRegistry registry(&launcher);
    QSignalSpy pending(&launcher, &ActionLauncher::outputPending);
    QSignalSpy reported(&launcher, &ActionLauncher::reported);
    QVERIFY(registry.run(QStringLiteral("shrink"), dir.filePath(QStringLiteral("clip.mp4"))));
    QVERIFY(QFile::rename(output, dir.filePath(QStringLiteral("old"))));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("replacement");
    file.close();
    QTRY_COMPARE(reported.size(), 1);
    QVERIFY(reported.first().first().toString().contains(QStringLiteral("Output changed")));
    QCOMPARE(pending.size(), 0);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArray("replacement"));
  }

  void failedTrackedEmptyOutputIsRemovedOnlyIfUnchanged_data() {
    QTest::addColumn<bool>("replaceAtFinish");
    QTest::newRow("owned-empty") << false;
    QTest::newRow("replaced-after-finish") << true;
  }

  void failedTrackedEmptyOutputIsRemovedOnlyIfUnchanged() {
    QFETCH(bool, replaceAtFinish);
    QTemporaryDir dir;
    const QString output = dir.filePath(QStringLiteral("output.png"));
    ActionLauncher launcher;
    QSignalSpy settled(&launcher, &ActionLauncher::outputSettled);
    QSignalSpy failed(&launcher, &ActionLauncher::failed);
    QVERIFY(launcher.runTracked(QStringLiteral("sh"),
      {QStringLiteral("-c"), QStringLiteral(": > \"$1\"; exit 1"),
       QStringLiteral("helper"), output}, {}, output));
    if (replaceAtFinish) {
      connect(&launcher, &ActionLauncher::pendingOutputsChanged, &launcher, [&] {
        QVERIFY(!launcher.isPending(output));
        QVERIFY(QFile::rename(output, dir.filePath(QStringLiteral("owned"))));
        QFile replacement(output);
        QVERIFY(replacement.open(QIODevice::WriteOnly));
      });
    }
    QTRY_COMPARE(settled.size(), 1);
    QCOMPARE(settled.first().at(1).toBool(), false);
    QCOMPARE(failed.size(), 1);
    QCOMPARE(QFileInfo::exists(output), replaceAtFinish);
    if (replaceAtFinish) QCOMPARE(QFileInfo(output).size(), 0);
  }

  void tailscalePeersAreTheMachinesThatCanTakeAFile() {
    QVariantList peers;
    QString error;

    QVERIFY(!TailscalePeers::parse(R"({"BackendState":"NeedsLogin","Self":{"UserID":0}})", &peers,
                                   &error));
    QVERIFY(error.contains(QStringLiteral("not logged in")));
    QVERIFY(!TailscalePeers::parse("not json", &peers, &error));
    QVERIFY(!error.isEmpty());

    // The daemon's own verdict wins: the offline laptop and the machine owned
    // by someone else are out, the phone is in, and a daemon too old to give
    // a verdict falls back to online and same owner.
    const QByteArray running = R"({
      "BackendState": "Running",
      "Self": {"UserID": 7, "HostName": "desk"},
      "Peer": {
        "a": {"HostName": "phone", "DNSName": "phone.tail.ts.net.", "OS": "android",
              "UserID": 7, "Online": true, "TaildropTarget": 1},
        "b": {"HostName": "laptop", "DNSName": "laptop.tail.ts.net.", "OS": "linux",
              "UserID": 7, "Online": false, "TaildropTarget": 5},
        "c": {"HostName": "shared", "DNSName": "shared.tail.ts.net.", "OS": "linux",
              "UserID": 9, "Online": true, "TaildropTarget": 9},
        "d": {"HostName": "old", "DNSName": "", "OS": "macOS",
              "UserID": 7, "Online": true, "TaildropTarget": 0},
        "e": {"HostName": "theirs", "DNSName": "theirs.tail.ts.net.", "OS": "windows",
              "UserID": 9, "Online": true, "TaildropTarget": 0}
      }})";
    QVERIFY(TailscalePeers::parse(running, &peers, &error));
    QVERIFY(error.isEmpty());
    QCOMPARE(peers.size(), 2);
    QCOMPARE(peers.at(0).toMap().value(QStringLiteral("name")).toString(), QStringLiteral("old"));
    QCOMPARE(peers.at(0).toMap().value(QStringLiteral("machine")).toString(),
             QStringLiteral("old"));
    QCOMPARE(peers.at(1).toMap().value(QStringLiteral("name")).toString(), QStringLiteral("phone"));
    QCOMPARE(peers.at(1).toMap().value(QStringLiteral("machine")).toString(),
             QStringLiteral("phone.tail.ts.net"));

    QVERIFY(TailscalePeers::parse(R"({"BackendState":"Running","Self":{"UserID":7},"Peer":{}})",
                                  &peers, &error));
    QVERIFY(peers.isEmpty());
    QVERIFY(error.contains(QStringLiteral("No other machine")));
  }

  void sendToMachineHandsTheMachineAndEveryFileToTheHouseSender() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray previousPath = qgetenv("PATH");
    const auto restorePath = qScopeGuard([&] { qputenv("PATH", previousPath); });

    // A stand-in for omarchy-tailscale-send that records its argv, one per
    // line, so the test can see exactly what the real one would be handed.
    const QString record = dir.filePath(QStringLiteral("argv.txt"));
    QFile script(dir.filePath(QStringLiteral("omarchy-tailscale-send")));
    QVERIFY(script.open(QIODevice::WriteOnly));
    script.write("#!/bin/sh\nfor a in \"$@\"; do printf '%s\\n' \"$a\"; done > \"" +
                 record.toUtf8() + "\"\n");
    script.close();
    QVERIFY(script.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                  QFileDevice::ExeOwner));
    QVERIFY(qputenv("PATH", dir.path().toUtf8()));

    ActionLauncher launcher;
    ActionRegistry registry(&launcher);
    QVERIFY(registry.available(QStringLiteral("tailscale")));
    QVERIFY(registry.appliesTo(QStringLiteral("tailscale"), true));
    QVERIFY(registry.appliesTo(QStringLiteral("tailscale"), false));

    const QString first = dir.filePath(QStringLiteral("a shot.png"));
    const QString second = dir.filePath(QStringLiteral("clip.mp4"));
    QVERIFY(registry.runBatchWith(
        QStringLiteral("tailscale"),
        {{QStringLiteral("machine"), QStringLiteral("laptop.tail.ts.net")}}, {first, second}));
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(record) && QFileInfo(record).size() > 0, 3000);
    QFile recorded(record);
    QVERIFY(recorded.open(QIODevice::ReadOnly | QIODevice::Text));
    const QStringList argv =
        QString::fromUtf8(recorded.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QCOMPARE(argv, (QStringList {QStringLiteral("laptop.tail.ts.net"), first, second}));
  }

  void clipToGifRunsRealConversionWithoutDesktopSideEffects() {
    if (QStandardPaths::findExecutable(QStringLiteral("omarchy-transcode")).isEmpty() ||
        QStandardPaths::findExecutable(QStringLiteral("ffmpeg")).isEmpty()) {
      QSKIP("omarchy-transcode or ffmpeg not installed");
    }
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    // Keep the real conversion, but never notify the desktop or replace the
    // user's clipboard from an automated test. The session bus stays blocked
    // when this suite runs in the local sandbox.
    const QString bin = dir.filePath(QStringLiteral("bin"));
    QVERIFY(QDir().mkpath(bin));
    for (const QString& name : {QStringLiteral("omarchy-notification-send"), QStringLiteral("wl-copy")}) {
      QFile helper(bin + QLatin1Char('/') + name);
      QVERIFY(helper.open(QIODevice::WriteOnly));
      helper.write(name == QStringLiteral("wl-copy") ? "#!/bin/sh\ncat >/dev/null\n"
                                                     : "#!/bin/sh\nexit 0\n");
      helper.close();
      QVERIFY(helper.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                    QFileDevice::ExeOwner));
    }
    const QByteArray previousPath = qgetenv("PATH");
    const auto restorePath = qScopeGuard([&] { qputenv("PATH", previousPath); });
    QVERIFY(qputenv("PATH", bin.toUtf8() + ':' + previousPath));

    const QString source = dir.filePath(QStringLiteral("screenrecording-2026-09-02_09-00-00.mp4"));
    QProcess ffmpeg;
    ffmpeg.start(QStandardPaths::findExecutable(QStringLiteral("ffmpeg")),
                 {QStringLiteral("-loglevel"), QStringLiteral("error"), QStringLiteral("-f"),
                  QStringLiteral("lavfi"), QStringLiteral("-i"),
                  QStringLiteral("testsrc2=size=320x240:rate=10:duration=3"),
                  QStringLiteral("-c:v"), QStringLiteral("libx264"), QStringLiteral("-pix_fmt"),
                  QStringLiteral("yuv420p"), source});
    QVERIFY(ffmpeg.waitForFinished(30000));
    QCOMPARE(ffmpeg.exitCode(), 0);

    // The exact path the Clip to GIF button takes, with the real tool.
    ActionLauncher launcher;
    ActionRegistry registry(&launcher);
    QSignalSpy failed(&launcher, &ActionLauncher::failed);
    QSignalSpy settled(&launcher, &ActionLauncher::outputSettled);
    QVERIFY(registry.run(QStringLiteral("gif"), source));
    QTRY_COMPARE_WITH_TIMEOUT(settled.size(), 1, 60000);
    if (!failed.isEmpty()) {
      qWarning() << "failure reported:" << failed.last().at(0).toString();
    }
    QCOMPARE(settled.last().at(1).toBool(), true);
    const QString output =
        dir.filePath(QStringLiteral("screenrecording-2026-09-02_09-00-00-720p.gif"));
    QVERIFY(QFileInfo(output).size() > 0);
  }

  void trashIsRecoverableAndMissingFilesFailClearly() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("recover me.txt"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("keep this recoverable");
    file.close();

    ActionLauncher launcher;
    QSignalSpy failed(&launcher, &ActionLauncher::failed);
    const bool moved = launcher.moveToTrash(path);
    QVERIFY2(moved, failed.isEmpty() ? "moveToTrash failed without a message"
                                     : qPrintable(failed.last().first().toString()));
    QVERIFY(!QFileInfo::exists(path));

    const QDir trash(m_scratch.filePath(QStringLiteral("data/Trash/files")));
    QVERIFY2(!trash.entryList({QStringLiteral("recover me*")}, QDir::Files).isEmpty(),
             qPrintable(trash.absolutePath()));

    QVERIFY(!launcher.moveToTrash(path));
    QCOMPARE(failed.size(), 1);
    QCOMPARE(failed.first().first().toString(), QStringLiteral("That file is no longer there"));
  }

  void permanentDeleteSkipsTrashAndDoesNotFollowLinksOrRemoveDirectories() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString target = dir.filePath(QStringLiteral("permanent original.txt"));
    QFile file(target);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("keep through link deletion");
    file.close();
    const QString alias = dir.filePath(QStringLiteral("permanent link.txt"));
    QVERIFY(QFile::link(target, alias));
    ActionLauncher launcher;
    QSignalSpy failed(&launcher, &ActionLauncher::failed);
    const QDir trash(m_scratch.filePath(QStringLiteral("data/Trash/files")));
    const QStringList before = trash.entryList(QDir::Files);
    QVERIFY(launcher.deletePermanently(alias));
    QVERIFY(!QFileInfo(alias).isSymLink());
    QVERIFY(QFile::exists(target));
    QVERIFY(QFile::link(dir.filePath(QStringLiteral("missing.txt")), alias));
    QVERIFY(launcher.deletePermanently(alias));
    QVERIFY(!QFileInfo(alias).isSymLink());
    QVERIFY(launcher.deletePermanently(target));
    QVERIFY(!QFile::exists(target));
    QCOMPARE(trash.entryList(QDir::Files), before);
    QVERIFY(!launcher.deletePermanently(target));
    QVERIFY(!launcher.deletePermanently(dir.path()));
    QVERIFY(QDir(dir.path()).exists());
    QCOMPARE(failed.size(), 2);
  }

  void permanentDeleteTakesTheSidecarsWithTheFile() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString photo = dir.filePath(QStringLiteral("photo.jpg"));
    const QString sidecar = photo + QStringLiteral(".xmp");
    const QString unrelated = dir.filePath(QStringLiteral("other.jpg.xmp"));
    QVERIFY(writeFile(photo, "picture"));
    QVERIFY(writeFile(sidecar, "<x:xmpmeta/>"));
    QVERIFY(writeFile(unrelated, "<x:xmpmeta/>"));
    ActionLauncher launcher;
    QSignalSpy failed(&launcher, &ActionLauncher::failed);
    const QVariantMap captured = launcher.capturePermanentDelete(photo);
    const QVariantList sidecars = captured.value(QStringLiteral("sidecars")).toList();
    QCOMPARE(sidecars.size(), 1);
    QCOMPARE(sidecars.first().toMap().value(QStringLiteral("name")).toString(), QStringLiteral("photo.jpg.xmp"));
    QVERIFY(launcher.deleteCapturedPermanently(captured));
    QVERIFY(!QFile::exists(photo));
    QVERIFY(!QFile::exists(sidecar));
    QVERIFY(QFile::exists(unrelated));
    QCOMPARE(failed.size(), 0);

    // By path as well.
    QVERIFY(writeFile(photo, "picture"));
    QVERIFY(writeFile(sidecar, "<x:xmpmeta/>"));
    QVERIFY(launcher.deletePermanently(photo));
    QVERIFY(!QFile::exists(photo));
    QVERIFY(!QFile::exists(sidecar));

    // A file with no sidecar captures none.
    QVERIFY(writeFile(photo, "picture"));
    QVERIFY(launcher.capturePermanentDelete(photo).value(QStringLiteral("sidecars")).toList().isEmpty());

    // A sidecar replaced after the prompt is not the file that was shown:
    // it stays, and that is said.
    QVERIFY(writeFile(sidecar, "<x:xmpmeta/>"));
    const QVariantMap stale = launcher.capturePermanentDelete(photo);
    QCOMPARE(stale.value(QStringLiteral("sidecars")).toList().size(), 1);
    const QString replacement = dir.filePath(QStringLiteral("replacement"));
    QVERIFY(writeFile(replacement, "someone else's"));
    QCOMPARE(::rename(QFile::encodeName(replacement).constData(), QFile::encodeName(sidecar).constData()), 0);
    QVERIFY(launcher.deleteCapturedPermanently(stale));
    QVERIFY(!QFile::exists(photo));
    QCOMPARE(readFile(sidecar), QByteArray("someone else's"));
    QCOMPARE(failed.size(), 1);
    QVERIFY(failed.first().first().toString().contains(QStringLiteral("photo.jpg.xmp")));

    // One that is already gone is not an error.
    QVERIFY(QFile::remove(sidecar));
    QVERIFY(writeFile(photo, "picture"));
    QVERIFY(writeFile(sidecar, "<x:xmpmeta/>"));
    const QVariantMap gone = launcher.capturePermanentDelete(photo);
    QVERIFY(QFile::remove(sidecar));
    QVERIFY(launcher.deleteCapturedPermanently(gone));
    QCOMPARE(failed.size(), 1);

    // A linked sidecar goes as the link; what it points to stays.
    const QString kept = dir.filePath(QStringLiteral("kept.xmp"));
    QVERIFY(writeFile(kept, "<x:xmpmeta/>"));
    QVERIFY(writeFile(photo, "picture"));
    QVERIFY(QFile::link(kept, sidecar));
    const QVariantMap linked = launcher.capturePermanentDelete(photo);
    QCOMPARE(linked.value(QStringLiteral("sidecars")).toList().size(), 1);
    QVERIFY(launcher.deleteCapturedPermanently(linked));
    QVERIFY(!QFile::exists(photo));
    QVERIFY(!QFileInfo(sidecar).isSymLink());
    QCOMPARE(readFile(kept), QByteArray("<x:xmpmeta/>"));
    QCOMPARE(failed.size(), 1);

    // One that could not be looked up is not known to be gone, and is said.
    QVERIFY(writeFile(photo, "picture"));
    QVariantMap unreadable = launcher.capturePermanentDelete(photo);
    unreadable.insert(QStringLiteral("sidecars"),
                      QVariantList{QVariantMap{{QStringLiteral("name"), QString(300, QLatin1Char('x'))},
                                               {QStringLiteral("device"), QStringLiteral("1")},
                                               {QStringLiteral("inode"), QStringLiteral("1")}}});
    QVERIFY(launcher.deleteCapturedPermanently(unreadable));
    QVERIFY(!QFile::exists(photo));
    QCOMPARE(failed.size(), 2);
  }

  void permanentDeleteAnchorsTheParentAndRefusesReplacedEntries() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString first = dir.filePath(QStringLiteral("first"));
    const QString second = dir.filePath(QStringLiteral("second"));
    const QString parentAlias = dir.filePath(QStringLiteral("parent-alias"));
    QVERIFY(QDir().mkpath(first));
    QVERIFY(QDir().mkpath(second));
    for (const QString& parent : {first, second}) {
      QFile file(parent + QStringLiteral("/same.jpg"));
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write("disposable");
    }
    QVERIFY(QFile::link(first, parentAlias));
    ActionLauncher launcher;
    const auto captured = launcher.capturePermanentDelete(parentAlias + QStringLiteral("/same.jpg"));
    QVERIFY(!captured.isEmpty());
    QVERIFY(QFile::remove(parentAlias));
    QVERIFY(QFile::link(second, parentAlias));
    QVERIFY(launcher.deleteCapturedPermanently(captured));
    QVERIFY(!QFile::exists(first + QStringLiteral("/same.jpg")));
    QVERIFY(QFile::exists(second + QStringLiteral("/same.jpg")));

    const QString path = second + QStringLiteral("/same.jpg");
    const auto replacement = launcher.capturePermanentDelete(path);
    QVERIFY(QFile::rename(path, second + QStringLiteral("/kept.jpg")));
    QVERIFY(QFile::copy(second + QStringLiteral("/kept.jpg"), path));
    QVERIFY(!launcher.deleteCapturedPermanently(replacement));
    QVERIFY(QFile::exists(path));

    const auto movedParent = launcher.capturePermanentDelete(path);
    QVERIFY(QDir().rename(second, dir.filePath(QStringLiteral("moved"))));
    QVERIFY(QFile::link(first, second));
    QVERIFY(!launcher.deleteCapturedPermanently(movedParent));
    QVERIFY(QFile::exists(dir.filePath(QStringLiteral("moved/same.jpg"))));

    // An intermediate ancestor can redirect open even with O_NOFOLLOW on the
    // final parent. A hard-linked entry makes the parent identity decisive.
    const QString ancestor = dir.filePath(QStringLiteral("ancestor"));
    const QString other = dir.filePath(QStringLiteral("other"));
    QVERIFY(QDir().mkpath(ancestor + QStringLiteral("/nested")));
    QVERIFY(QDir().mkpath(other + QStringLiteral("/nested")));
    const QString original = ancestor + QStringLiteral("/nested/same.jpg");
    const QString hardLink = other + QStringLiteral("/nested/same.jpg");
    QVERIFY(QFile::copy(dir.filePath(QStringLiteral("moved/kept.jpg")), original));
    QCOMPARE(::link(QFile::encodeName(original).constData(), QFile::encodeName(hardLink).constData()), 0);
    const auto intermediate = launcher.capturePermanentDelete(original);
    QVERIFY(!intermediate.isEmpty());
    QVERIFY(QDir().rename(ancestor, dir.filePath(QStringLiteral("ancestor-kept"))));
    QVERIFY(QFile::link(other, ancestor));
    QVERIFY(!launcher.deleteCapturedPermanently(intermediate));
    QVERIFY(QFile::exists(hardLink));
    QVERIFY(QFile::exists(dir.filePath(QStringLiteral("ancestor-kept/nested/same.jpg"))));
  }

  // --- Thumbnails -------------------------------------------------------

  void indexShutdownCancelsQueuedWorkBeforeDrainingThePool() {
    QTemporaryDir dir;
    QImage image(64, 64, QImage::Format_RGB32);
    image.fill(Qt::green);
    for (int index = 0; index < 8; ++index) {
      QVERIFY(image.save(dir.filePath(QStringLiteral("photo%1.png").arg(index)), "PNG"));
    }
    AppSettings settings;
    QVERIFY(settings.addLibraryFolder(QUrl::fromLocalFile(dir.path())));
    CaptureModel model(&settings);
    QTRY_VERIFY_WITH_TIMEOUT(!model.scanning(), 5000);
    QThreadPool* pool = QThreadPool::globalInstance();
    pool->waitForDone();
    const int threads = pool->maxThreadCount();
    pool->setMaxThreadCount(1);
    DuplicateIndex duplicates(&model);
    SimilarityIndex similarities(&model);
    QSemaphore entered, release;
    pool->start([&] { entered.release(); release.acquire(); });
    const auto restorePool = qScopeGuard([&] {
      release.release();
      pool->waitForDone();
      pool->setMaxThreadCount(threads);
    });
    QVERIFY(entered.tryAcquire(1, 1000));
    duplicates.setActive(true);
    similarities.setActive(true);
    duplicates.refresh();
    similarities.refresh();
    QTRY_VERIFY(duplicates.scanning() && similarities.scanning());
    QVERIFY(duplicates.total() > 0 && similarities.total() > 0);
    QElapsedTimer timer; timer.start();
    duplicates.requestStop();
    similarities.requestStop();
    model.requestStop();
    release.release();
    QVERIFY(pool->waitForDone(QDeadlineTimer(1500)));
    qInfo() << "PERF cancelled index drain ms" << timer.nsecsElapsed() / 1e6;
    QTRY_VERIFY(!duplicates.scanning() && !similarities.scanning());
    QCOMPARE(duplicates.completed(), 0);
    QCOMPARE(similarities.completed(), 0);
    QVERIFY(duplicates.groups().isEmpty() && similarities.groups().isEmpty());
  }

  void diskThumbnailVersionsSurviveRemountAndReuseValidLegacyTiles() {
    struct stat info {};
    info.st_size = 123;
    info.st_mtim = {456, 789};
    info.st_ctim = {987, 654};
    const QString key = FileVersion::diskKey(info);
    info.st_dev = 100; info.st_ino = 200;
    QCOMPARE(FileVersion::diskKey(info), key);
    ++info.st_ctim.tv_nsec;
    QVERIFY(FileVersion::diskKey(info) != key);

    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("legacy.bmp"));
    QImage source(16, 16, QImage::Format_RGB32);
    source.fill(Qt::blue);
    QVERIFY(source.save(path, "BMP"));
    const QFileInfo file(path);
    const QString identity = QStringLiteral("cover3|%1|%2|%3|8x8|t20")
        .arg(path).arg(file.size()).arg(file.lastModified().toMSecsSinceEpoch());
    const QString cache = ThumbnailCache::cacheDirectory() + QLatin1Char('/') +
        QString::fromLatin1(QCryptographicHash::hash(identity.toUtf8(), QCryptographicHash::Md5).toHex())
        + QStringLiteral(".jpg");
    QVERIFY(QDir().mkpath(ThumbnailCache::cacheDirectory()));
    QImage oldTile(8, 8, QImage::Format_RGB32);
    oldTile.fill(Qt::red);
    QVERIFY(oldTile.save(cache));
    // A deliberately distinct cached color proves the old entry was read.
    QVERIFY(ThumbnailCache::thumbnail(path, QSize(8, 8), 1.0).pixelColor(4, 4).red() > 200);
    struct stat status {};
    QVERIFY(::stat(QFile::encodeName(path).constData(), &status) == 0);
    const timespec times[2] = {status.st_atim, status.st_mtim};
    QTest::qWait(5);
    source.fill(Qt::green);
    QVERIFY(source.save(path, "BMP"));
    QVERIFY(::utimensat(AT_FDCWD, QFile::encodeName(path).constData(), times, 0) == 0);
    QVERIFY(ThumbnailCache::thumbnail(path, QSize(8, 8), 1.0).pixelColor(4, 4).green() > 100);
  }

  void thumbnailVersionsCoverPreservedTimesAndNanoseconds() {
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("photo.bmp"));
    QImage image(32, 32, QImage::Format_RGB32);
    image.fill(Qt::red);
    QVERIFY(image.save(path, "BMP"));
    const auto scan = [&] { return CaptureScanner::scan({{dir.path(), 1}}).first(); };
    const auto original = scan();
    QVERIFY(!original.thumbnailVersion.isEmpty());
    QVERIFY(ThumbnailCache::thumbnail(path, QSize(8, 8), 1.0).pixelColor(4, 4).red() > 200);
    struct stat status {};
    QVERIFY(::stat(QFile::encodeName(path).constData(), &status) == 0);
    const timespec times[2] = {status.st_atim, {status.st_mtim.tv_sec,
        status.st_mtim.tv_nsec % 1000000 == 999999 ? status.st_mtim.tv_nsec - 1
                                                  : status.st_mtim.tv_nsec + 1}};
    image.fill(Qt::blue);
    QVERIFY(image.save(path, "BMP"));
    QVERIFY(::utimensat(AT_FDCWD, QFile::encodeName(path).constData(), times, 0) == 0);
    const auto rewritten = scan();
    QCOMPARE(rewritten.modified, original.modified);
    QCOMPARE(rewritten.bytes, original.bytes);
    QCOMPARE(rewritten.inode, original.inode);
    QVERIFY(rewritten.thumbnailVersion != original.thumbnailVersion);
    QVERIFY(ThumbnailCache::thumbnail(path, QSize(8, 8), 1.0).pixelColor(4, 4).blue() > 200);
    // Restoring the exact mtime still refreshes Qt's URL and the disk entry.
    QTest::qWait(5);
    image.fill(Qt::red);
    QVERIFY(image.save(path, "BMP"));
    QVERIFY(::utimensat(AT_FDCWD, QFile::encodeName(path).constData(), times, 0) == 0);
    const auto preservedWrite = scan();
    QCOMPARE(preservedWrite.modified, rewritten.modified);
    QCOMPARE(preservedWrite.bytes, rewritten.bytes);
    QCOMPARE(preservedWrite.inode, rewritten.inode);
    QVERIFY(preservedWrite.thumbnailVersion != rewritten.thumbnailVersion);
    QVERIFY(ThumbnailCache::thumbnail(path, QSize(8, 8), 1.0).pixelColor(4, 4).red() > 200);
    image = QImage(40, 32, QImage::Format_RGB32);
    image.fill(Qt::green);
    QVERIFY(image.save(path, "BMP"));
    const timespec preserved[2] = {status.st_atim, status.st_mtim};
    QVERIFY(::utimensat(AT_FDCWD, QFile::encodeName(path).constData(), preserved, 0) == 0);
    const auto resized = scan();
    QCOMPARE(resized.modified, original.modified);
    QVERIFY(resized.bytes != original.bytes);
    QVERIFY(resized.thumbnailVersion != original.thumbnailVersion);
    QVERIFY(ThumbnailCache::thumbnail(path, QSize(8, 8), 1.0).pixelColor(4, 4).green() > 100);
    // Unchanged requests, including equivalent capped DPR, reuse their disk entries.
    const QDir cache(ThumbnailCache::cacheDirectory());
    const int entries = cache.entryList({QStringLiteral("*.jpg")}, QDir::Files).size();
    for (int repeat = 0; repeat < 4; ++repeat) {
      QVERIFY(!ThumbnailCache::thumbnail(path, QSize(8, 8), 1.0).isNull());
    }
    QCOMPARE(cache.entryList({QStringLiteral("*.jpg")}, QDir::Files).size(), entries);
  }

  void thumbnailCoversTheTileWithoutUpscaling() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("photo.png"));
    QImage image(400, 300, QImage::Format_RGB32);
    image.fill(Qt::blue);
    QVERIFY(image.save(path, "PNG"));

    // A wide tile from a 4:3 source: the short side has to meet the tile so
    // the grid's crop never stretches, and the aspect must survive.
    const QImage tile = ThumbnailCache::thumbnail(path, QSize(200, 100), 1.0);
    QVERIFY(!tile.isNull());
    QCOMPARE(tile.width(), 200);
    QCOMPARE(tile.height(), 150);

    // Provider URLs carry the screen ratio; callers supply logical sizes.
    for (const qreal ratio : {1.0, 1.5, 2.0}) {
      const QImage scaled = ThumbnailCache::thumbnail(path, QSize(100, 50), ratio);
      QCOMPARE(scaled.width(), qRound(100 * ratio));
      QVERIFY(qAbs(scaled.height() - 75 * ratio) <= 1);
    }

    // A source smaller than the tile is left alone rather than blown up.
    const QImage small = ThumbnailCache::thumbnail(path, QSize(800, 800), 1.0);
    QCOMPARE(small.size(), image.size());
  }

  void derivedFilesWearTheirSourcesTile() {
    if (QStandardPaths::findExecutable(QStringLiteral("ffmpeg")).isEmpty() ||
        QStandardPaths::findExecutable(QStringLiteral("ffmpegthumbnailer")).isEmpty()) {
      QSKIP("ffmpeg or ffmpegthumbnailer not installed");
    }
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    // Dark for the opening quarter then green, the shape of a screen
    // recording that starts on an idle desktop. Short on purpose: a short
    // re-encode has a single keyframe, the case where a percent seek fails
    // and the derived file used to fall back to its dark first frame.
    const QString source = dir.filePath(QStringLiteral("screenrecording-2026-09-02_10-40-00.mp4"));
    QProcess ffmpeg;
    ffmpeg.start(QStandardPaths::findExecutable(QStringLiteral("ffmpeg")),
                 {QStringLiteral("-loglevel"), QStringLiteral("error"), QStringLiteral("-f"),
                  QStringLiteral("lavfi"), QStringLiteral("-i"),
                  QStringLiteral("color=0x0a0a0a:s=320x240:r=30:d=2"), QStringLiteral("-f"),
                  QStringLiteral("lavfi"), QStringLiteral("-i"),
                  QStringLiteral("color=0x22aa66:s=320x240:r=30:d=6"),
                  QStringLiteral("-filter_complex"), QStringLiteral("[0][1]concat=n=2:v=1"),
                  QStringLiteral("-c:v"), QStringLiteral("libx264"), QStringLiteral("-pix_fmt"),
                  QStringLiteral("yuv420p"), source});
    QVERIFY(ffmpeg.waitForFinished(30000));
    QCOMPARE(ffmpeg.exitCode(), 0);

    // The derived names omarchy-transcode writes. Contents deliberately
    // unrelated (a black frame), because the tile must come from the source.
    const QString gif =
        dir.filePath(QStringLiteral("screenrecording-2026-09-02_10-40-00-720p.gif"));
    const QString resized =
        dir.filePath(QStringLiteral("screenrecording-2026-09-02_10-40-00-1080p.mp4"));
    QProcess black;
    black.start(QStandardPaths::findExecutable(QStringLiteral("ffmpeg")),
                {QStringLiteral("-loglevel"), QStringLiteral("error"), QStringLiteral("-f"),
                 QStringLiteral("lavfi"), QStringLiteral("-i"),
                 QStringLiteral("color=black:s=320x240:r=10:d=1"), gif});
    QVERIFY(black.waitForFinished(30000));
    QCOMPARE(black.exitCode(), 0);
    QVERIFY(QFile::copy(source, resized));

    const QImage sourceTile = ThumbnailCache::thumbnail(source, QSize(80, 60), 1.0, 20);
    const QImage gifTile = ThumbnailCache::thumbnail(gif, QSize(80, 60), 1.0, 20);
    const QImage resizedTile = ThumbnailCache::thumbnail(resized, QSize(80, 60), 1.0, 20);
    QVERIFY(!sourceTile.isNull());
    QCOMPARE(gifTile, sourceTile);
    QCOMPARE(resizedTile, sourceTile);
    const auto before = CaptureScanner::scan({{gif, 1}}).first().thumbnailVersion;
    // Preserve the derived files and invalidate only their shared dependency.
    QVERIFY(QFile::rename(source, source + QStringLiteral(".saved")));
    const QImage standalone = ThumbnailCache::thumbnail(gif, QSize(80, 60), 1.0, 20);
    QVERIFY(!standalone.isNull());
    QVERIFY(standalone != gifTile);
    const auto missing = CaptureScanner::scan({{gif, 1}}).first().thumbnailVersion;
    QVERIFY(missing != before);
    QFile corrupt(source);
    QVERIFY(corrupt.open(QIODevice::WriteOnly));
    corrupt.write("not a video");
    corrupt.close();
    const QImage fallback = ThumbnailCache::thumbnail(resized, QSize(80, 60), 1.0, 20);
    QVERIFY(!fallback.isNull());
    QCOMPARE(fallback, resizedTile);
    const auto invalid = CaptureScanner::scan({{gif, 1}}).first().thumbnailVersion;
    QVERIFY(invalid != missing && invalid != before);
    ffmpeg.start(QStandardPaths::findExecutable(QStringLiteral("ffmpeg")),
                 {QStringLiteral("-y"), QStringLiteral("-loglevel"), QStringLiteral("error"),
                  QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"),
                  QStringLiteral("color=blue:s=320x240:r=10:d=3"),
                  QStringLiteral("-c:v"), QStringLiteral("libx264"), source});
    QVERIFY(ffmpeg.waitForFinished(30000));
    QCOMPARE(ffmpeg.exitCode(), 0);
    const QImage rewritten = ThumbnailCache::thumbnail(gif, QSize(80, 60), 1.0, 20);
    QVERIFY(!rewritten.isNull());
    QVERIFY(rewritten != gifTile);
    QVERIFY(CaptureScanner::scan({{gif, 1}}).first().thumbnailVersion != invalid);
    QVERIFY(QFile::remove(source));
    QVERIFY(QFile::rename(source + QStringLiteral(".saved"), source));
    QCOMPARE(ThumbnailCache::thumbnail(gif, QSize(80, 60), 1.0, 20), gifTile);

  }

  void animatedGifThumbnailSeeksLikeAVideo() {
    if (QStandardPaths::findExecutable(QStringLiteral("ffmpeg")).isEmpty()) {
      QSKIP("ffmpeg not installed");
    }
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    // One second of red then four of blue, so frame zero and the 20% frame a
    // video's tile would show are unmistakably different colours.
    const QString path = dir.filePath(QStringLiteral("clip-720p.gif"));
    QProcess ffmpeg;
    ffmpeg.start(QStandardPaths::findExecutable(QStringLiteral("ffmpeg")),
                 {QStringLiteral("-loglevel"), QStringLiteral("error"), QStringLiteral("-f"),
                  QStringLiteral("lavfi"), QStringLiteral("-i"),
                  QStringLiteral("color=red:s=64x64:r=5:d=1"), QStringLiteral("-f"),
                  QStringLiteral("lavfi"), QStringLiteral("-i"),
                  QStringLiteral("color=blue:s=64x64:r=5:d=4"), QStringLiteral("-filter_complex"),
                  QStringLiteral("[0][1]concat=n=2:v=1"), path});
    QVERIFY(ffmpeg.waitForFinished(15000));
    QCOMPARE(ffmpeg.exitCode(), 0);

    // The default grid seek is 20%: past the red opening, into the blue.
    const QImage tile = ThumbnailCache::thumbnail(path, QSize(64, 64), 1.0, 20);
    QVERIFY(!tile.isNull());
    const QColor centre = tile.pixelColor(tile.width() / 2, tile.height() / 2);
    // The GIF palette dims pure blue, so compare channels rather than expect
    // full saturation.
    QVERIFY2(
        centre.blue() > 120 && centre.red() < 80,
        qPrintable(QStringLiteral("expected the 20%% frame (blue), got %1").arg(centre.name())));
  }

  // These tools consume only temporary files, never a real selection or printer.
  void submissionsConfirmOnlyAfterSuccessfulCompletion_data() {
    QTest::addColumn<QByteArray>("ending");
    QTest::addColumn<bool>("success");
    QTest::addColumn<QString>("diagnostic");
    QTest::newRow("accepted") << QByteArray("printf 'request id is mock-42\\n'\nexit 0\n")
                             << true << QStringLiteral("mock-42");
    QTest::newRow("rejected") << QByteArray("printf 'printer unavailable\\n' >&2\nexit 7\n")
                             << false << QStringLiteral("printer unavailable");
    QTest::newRow("crashed") << QByteArray("ulimit -c 0\nkill -KILL $$\n")
                            << false << QStringLiteral("did not finish");
  }

  void submissionsConfirmOnlyAfterSuccessfulCompletion() {
    QFETCH(QByteArray, ending);
    QFETCH(bool, success);
    QFETCH(QString, diagnostic);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QFile tool(dir.filePath(QStringLiteral("lp")));
    QVERIFY(tool.open(QIODevice::WriteOnly));
    tool.write("#!/bin/sh\n/bin/sleep 0.2\nprintf '%s\\n' \"$@\" > \"$1.args\"\n" + ending);
    tool.close();
    QVERIFY(tool.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                QFileDevice::ExeOwner));
    const QByteArray previousPath = qgetenv("PATH");
    const auto restore = qScopeGuard([&] { qputenv("PATH", previousPath); });
    QVERIFY(qputenv("PATH", dir.path().toUtf8()));
    const QString path = dir.filePath(QStringLiteral("photo ; $(touch nope) # ü.png"));
    QFile input(path);
    QVERIFY(input.open(QIODevice::WriteOnly));
    input.write("original");
    input.close();

    ActionLauncher launcher;
    QSignalSpy reported(&launcher, &ActionLauncher::reported);
    QSignalSpy failed(&launcher, &ActionLauncher::failed);
    QSignalSpy finished(&launcher, &ActionLauncher::submissionFinished);
    bool heartbeat = false;
    QTimer::singleShot(10, &launcher, [&] { heartbeat = true; });
    QVERIFY(launcher.runSubmission(QStringLiteral("lp"), {path}, QStringLiteral("cups"),
                                   QStringLiteral("Submitted to the print queue")));
    QCOMPARE(reported.size(), 0);
    QCOMPARE(finished.size(), 0);
    QTRY_VERIFY_WITH_TIMEOUT(heartbeat, 1000);
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 3000);
    QCOMPARE(finished.first().at(1).toBool(), success);
    QCOMPARE(reported.size(), success ? 1 : 0);
    QCOMPARE(failed.size(), success ? 0 : 1);
    QVERIFY(finished.first().at(2).toString().contains(diagnostic));
    QFile arguments(path + QStringLiteral(".args"));
    QVERIFY(arguments.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(arguments.readAll()), path + QLatin1Char('\n'));
    QVERIFY(input.open(QIODevice::ReadOnly));
    QCOMPARE(input.readAll(), QByteArray("original"));
  }

  void submissionsReportFailedStartAndSurviveLauncherDestruction() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto writeTool = [&](const QByteArray& body) {
      QFile file(dir.filePath(QStringLiteral("lp")));
      if (!file.open(QIODevice::WriteOnly)) return false;
      file.write(body);
      file.close();
      return file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                 QFileDevice::ExeOwner);
    };
    const QByteArray previousPath = qgetenv("PATH");
    const auto restore = qScopeGuard([&] { qputenv("PATH", previousPath); });
    QVERIFY(qputenv("PATH", dir.path().toUtf8()));
    ActionLauncher launcher;
    QSignalSpy failed(&launcher, &ActionLauncher::failed);
    QSignalSpy finished(&launcher, &ActionLauncher::submissionFinished);
    QVERIFY(!launcher.runSubmission(QStringLiteral("lp"), {}));
    QCOMPARE(failed.size(), 1);
    QVERIFY(writeTool("#!/does/not/exist\n"));
    QVERIFY(launcher.runSubmission(QStringLiteral("lp"), {}));
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 3000);
    QCOMPARE(failed.size(), 2);
    QVERIFY(!finished.first().at(1).toBool());

    QVERIFY(writeTool("#!/bin/sh\nexec /bin/sleep 10\n"));
    auto pending = std::make_unique<ActionLauncher>();
    bool completed = false;
    connect(pending.get(), &ActionLauncher::submissionFinished, this,
            [&] { completed = true; });
    QVERIFY(pending->runSubmission(QStringLiteral("lp"), {}));
    QTest::qWait(20);
    pending.reset();
    QTest::qWait(20);
    QVERIFY(!completed);
  }

  void imageCopyTracksWlCopyEvenWithAnInstalledHouseHelper_data() {
    QTest::addColumn<bool>("helper");
    QTest::addColumn<bool>("success");
    QTest::newRow("helper-installed-success") << true << true;
    QTest::newRow("helper-installed-failure") << true << false;
    QTest::newRow("direct-success") << false << true;
    QTest::newRow("direct-failure") << false << false;
  }

  void imageCopyTracksWlCopyEvenWithAnInstalledHouseHelper() {
    QFETCH(bool, helper);
    QFETCH(bool, success);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("image # ü.png"));
    QImage image(8, 8, QImage::Format_RGB32);
    image.fill(Qt::magenta);
    QVERIFY(image.save(path, "PNG"));
    // The installed house helper masks wl-copy's failure in --copy-only mode.
    // Presence of that helper must not change which completion we trust.
    if (helper) {
      QFile house(dir.filePath(QStringLiteral("omarchy-clipboard-paste-file")));
      QVERIFY(house.open(QIODevice::WriteOnly));
      house.write("#!/bin/sh\nprintf called > '");
      house.write(path.toUtf8());
      house.write(".helper-called'\nexit 0\n");
      house.close();
      QVERIFY(house.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                   QFileDevice::ExeOwner));
    }
    QFile tool(dir.filePath(QStringLiteral("wl-copy")));
    QVERIFY(tool.open(QIODevice::WriteOnly));
    tool.write("#!/bin/sh\n/bin/sleep 0.2\n/bin/cat > '");
    tool.write(path.toUtf8());
    tool.write(".copied'\nprintf '%s\\n' \"$@\" > '");
    tool.write(path.toUtf8());
    tool.write(".args'\n");
    tool.write(success ? "exit 0\n" : "echo clipboard-rejected >&2\nexit 4\n");
    tool.close();
    QVERIFY(tool.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                QFileDevice::ExeOwner));
    const QByteArray previousPath = qgetenv("PATH");
    const auto restore = qScopeGuard([&] { qputenv("PATH", previousPath); });
    QVERIFY(qputenv("PATH", dir.path().toUtf8()));
    ActionLauncher launcher;
    QSignalSpy finished(&launcher, &ActionLauncher::submissionFinished);
    QSignalSpy reported(&launcher, &ActionLauncher::reported);
    QSignalSpy failed(&launcher, &ActionLauncher::failed);
    QVERIFY(launcher.copyFile(path));
    QCOMPARE(reported.size(), 0);
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 3000);
    QCOMPARE(finished.first().at(1).toBool(), success);
    QCOMPARE(reported.size(), success ? 1 : 0);
    QCOMPARE(failed.size(), success ? 0 : 1);
    QFile copied(path + QStringLiteral(".copied"));
    QVERIFY(copied.open(QIODevice::ReadOnly));
    QFile original(path);
    QVERIFY(original.open(QIODevice::ReadOnly));
    QCOMPARE(copied.readAll(), original.readAll());
    QFile arguments(path + QStringLiteral(".args"));
    QVERIFY(arguments.open(QIODevice::ReadOnly));
    QCOMPARE(arguments.readAll(), QByteArray("--type\nimage/png\n"));
    QVERIFY(!QFileInfo::exists(path + QStringLiteral(".helper-called")));
  }

  void printBatchTracksEachCapturedFile() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString a = dir.filePath("first image.png"), b = dir.filePath("second image.png");
    QVERIFY(QImage(8, 8, QImage::Format_RGB32).save(a, "PNG"));
    QVERIFY(QImage(8, 8, QImage::Format_RGB32).save(b, "PNG"));
    const QString logPath = dir.filePath("printed.log");
    QFile tool(dir.filePath("lp"));
    QVERIFY(tool.open(QIODevice::WriteOnly));
    tool.write("#!/bin/sh\nprintf '%s\\n' \"$@\" >> \"$OMAROLL_TEST_LOG\"\nexit 0\n");
    tool.close();
    QVERIFY(tool.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    const QByteArray oldPath = qgetenv("PATH"), oldLog = qgetenv("OMAROLL_TEST_LOG");
    const auto restore = qScopeGuard([&] {
      qputenv("PATH", oldPath);
      if (oldLog.isNull()) qunsetenv("OMAROLL_TEST_LOG"); else qputenv("OMAROLL_TEST_LOG", oldLog);
    });
    qputenv("PATH", dir.path().toUtf8());
    qputenv("OMAROLL_TEST_LOG", logPath.toUtf8());
    ActionLauncher launcher;
    ActionRegistry registry(&launcher);
    QSignalSpy finished(&launcher, &ActionLauncher::submissionFinished);
    QSignalSpy reported(&launcher, &ActionLauncher::reported);
    QVERIFY(registry.runBatch("print", {a, b}));
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 2, 3000);
    QCOMPARE(reported.size(), 2);
    for (const auto& result : finished) QVERIFY(result.at(1).toBool());
    QFile log(logPath);
    QVERIFY(log.open(QIODevice::ReadOnly));
    QStringList actual = QString::fromUtf8(log.readAll()).split('\n', Qt::SkipEmptyParts);
    QStringList expected{a, b};
    actual.sort(); expected.sort();
    QCOMPARE(actual, expected);
  }

  // A JPEG goes on the clipboard as itself and as PNG, so Omarchy's history,
  // which keeps only image/png, records it.
  void jpegCopiesOfferPngBesideTheirOwnBytes() {
    const auto jpegOf = [](const QSize& size) {
      QImage image(size, QImage::Format_Grayscale8);
      image.fill(90);
      QByteArray bytes;
      QBuffer buffer(&bytes);
      buffer.open(QIODevice::WriteOnly);
      image.save(&buffer, "JPG", 50);
      return bytes;
    };
    const QByteArray small = jpegOf(QSize(16, 12));
    QVERIFY(ClipboardServe::mayOfferPng("image/jpeg"));
    QVERIFY(!ClipboardServe::mayOfferPng("image/png"));
    QCOMPARE(ClipboardServe::offeredTypes("image/jpeg", small),
             (QStringList{"image/jpeg", "image/png"}));
    QCOMPARE(ClipboardServe::offeredTypes("image/png", small), QStringList{"image/png"});
    // Too many pixels to encode inside clipboard history's two seconds: the
    // picture goes on as itself only, never with an empty PNG.
    const QByteArray large = jpegOf(QSize(6000, 4001));
    QVERIFY(qint64(6000) * 4001 > ClipboardServe::kMaxPngPixels);
    QCOMPARE(ClipboardServe::offeredTypes("image/jpeg", large), QStringList{"image/jpeg"});
    QCOMPARE(ClipboardServe::offeredTypes("image/jpeg", small, 100), QStringList{"image/jpeg"});
    // Nor past Qt's allocation limit, which would make the decode fail.
    const int limit = QImageReader::allocationLimit();
    const auto restoreLimit = qScopeGuard([limit] { QImageReader::setAllocationLimit(limit); });
    QImageReader::setAllocationLimit(1);
    QCOMPARE(ClipboardServe::offeredTypes("image/jpeg", jpegOf(QSize(2000, 2000))),
             QStringList{"image/jpeg"});
    QCOMPARE(ClipboardServe::offeredTypes("image/jpeg", "not a picture"), QStringList{"image/jpeg"});

    // Encoded upright: EXIF orientation 6 turns a 40x20 landscape on its side.
    QImage landscape(40, 20, QImage::Format_RGB32);
    landscape.fill(Qt::darkGreen);
    QByteArray jpeg;
    QBuffer buffer(&jpeg);
    QVERIFY(buffer.open(QIODevice::WriteOnly));
    QVERIFY(landscape.save(&buffer, "JPG"));
    const QByteArray exif = QByteArray::fromHex(
        "ffe10022" "457869660000" "4d4d002a00000008" "0001" "011200030000000100060000" "00000000");
    const QByteArray rotated = jpeg.left(2) + exif + jpeg.mid(2);
    const QByteArray png = ClipboardServe::encodePng(rotated);
    QVERIFY(png.startsWith("\x89PNG"));
    const QImage decoded = QImage::fromData(png, "PNG");
    QCOMPARE(decoded.size(), QSize(20, 40));
    QVERIFY(ClipboardServe::encodePng("not a picture").isEmpty());
  }

  // WebP, GIF and the other formats Qt reads go on as a file reference with a
  // PNG beside it, an animation's first frame. Video stays a reference alone.
  void clipboardOffersPngBesideOtherPictures() {
    QVERIFY(ClipboardServe::mayOfferPng("image/gif"));
    QVERIFY(!ClipboardServe::mayOfferPng("image/png"));
    QVERIFY(!ClipboardServe::mayOfferPng("image/svg+xml"));
    QVERIFY(!ClipboardServe::mayOfferPng("image/svg+xml-compressed"));
    QVERIFY(!ClipboardServe::mayOfferPng("video/mp4"));
    QVERIFY(!ClipboardServe::mayOfferPng("text/uri-list"));
    if (QImageReader::supportedMimeTypes().contains("image/webp"))
      QVERIFY(ClipboardServe::mayOfferPng("image/webp"));

    const QString gifPath = QFINDTESTDATA("fixtures/viewer/animated.gif");
    QFile gif(gifPath);
    QVERIFY(gif.open(QIODevice::ReadOnly));
    const QByteArray bytes = gif.readAll();
    // The URI also pastes as text, as wl-copy offered it, into a terminal.
    const QStringList uriTypes{"text/uri-list", "text/plain", "text/plain;charset=utf-8", "TEXT",
                               "STRING", "UTF8_STRING"};
    QCOMPARE(ClipboardServe::offeredTypes(QString::fromLatin1(ClipboardServe::kUriList), bytes),
             uriTypes + QStringList{"image/png"});
    QCOMPARE(ClipboardServe::offeredTypes("image/png", bytes), QStringList{"image/png"});
    QCOMPARE(ClipboardServe::offeredTypes(QString::fromLatin1(ClipboardServe::kUriList), "not a picture"),
             uriTypes);
    QCOMPARE(ClipboardServe::offeredTypes("image/jpeg", "not a picture"), QStringList{"image/jpeg"});
    QImageReader reader(gifPath);
    const QImage first = reader.read();
    QVERIFY(!first.isNull());
    QVERIFY(reader.imageCount() > 1 || reader.supportsAnimation());
    const QImage png = QImage::fromData(ClipboardServe::encodePng(bytes), "PNG");
    QCOMPARE(png.convertToFormat(QImage::Format_ARGB32), first.convertToFormat(QImage::Format_ARGB32));
    QCOMPARE(ClipboardServe::uriList("/tmp/a b#c.webp"), QByteArray("file:///tmp/a%20b%23c.webp\r\n"));

    // The app hands such a picture to the helper as a file reference. Where
    // the helper can't serve it, the plain reference goes through wl-copy.
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("loop # 1.gif"));
    QVERIFY(QFile::copy(gifPath, path));
    const auto executable = [&](const QString& name, const QByteArray& body) {
      QFile file(dir.filePath(name));
      if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
      file.write("#!/bin/sh\n" + body);
      file.close();
      return file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                 QFileDevice::ExeOwner);
    };
    const QString helperArgs = dir.filePath(QStringLiteral("helper.args"));
    const QString copied = dir.filePath(QStringLiteral("copied"));
    QVERIFY(executable(QStringLiteral("helper"),
                       "printf '%s\\n' \"$@\" > '" + helperArgs.toUtf8() + "'\nexit 3\n"));
    QVERIFY(executable(QStringLiteral("wl-copy"),
                       "printf '%s\\n' \"$@\" > '" + copied.toUtf8() + ".args'\n/bin/cat > '" +
                           copied.toUtf8() + "'\n"));
    const QByteArray previousPath = qgetenv("PATH");
    const QByteArray previousDisplay = qgetenv("WAYLAND_DISPLAY");
    const QByteArray previousSocket = qgetenv("WAYLAND_SOCKET");
    const auto restore = qScopeGuard([&] {
      qputenv("PATH", previousPath);
      previousDisplay.isNull() ? qunsetenv("WAYLAND_DISPLAY")
                               : qputenv("WAYLAND_DISPLAY", previousDisplay);
      if (!previousSocket.isNull()) qputenv("WAYLAND_SOCKET", previousSocket);
    });
    QVERIFY(qputenv("PATH", dir.path().toUtf8() + ":/usr/bin:/bin"));
    // Never a real compositor: the helper here is a script anyway.
    QVERIFY(qputenv("WAYLAND_DISPLAY", dir.filePath("no-such-display").toUtf8()));
    qunsetenv("WAYLAND_SOCKET");
    ActionLauncher launcher;
    launcher.setClipboardHelper(dir.filePath(QStringLiteral("helper")));
    QSignalSpy finished(&launcher, &ActionLauncher::submissionFinished);
    QSignalSpy failed(&launcher, &ActionLauncher::failed);
    QSignalSpy reported(&launcher, &ActionLauncher::reported);
    QVERIFY(launcher.copyFile(path));
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 8000);
    QVERIFY(finished.first().at(1).toBool());
    QCOMPARE(failed.size(), 0);
    QCOMPARE(reported.size(), 1);
    QCOMPARE(reported.first().first().toString(), QStringLiteral("Copied as a file"));
    QFile args(helperArgs);
    QVERIFY(args.open(QIODevice::ReadOnly));
    QCOMPARE(args.readAll(),
             QByteArray(ClipboardServe::kOption) + "\ntext/uri-list\n" + path.toUtf8() + "\n");
    QFile wlArgs(copied + QStringLiteral(".args"));
    QVERIFY(wlArgs.open(QIODevice::ReadOnly));
    QCOMPARE(wlArgs.readAll(), QByteArray("--type\ntext/uri-list\n"));
    QFile reference(copied);
    QVERIFY(reference.open(QIODevice::ReadOnly));
    QCOMPARE(reference.readAll(), ClipboardServe::uriList(path));

    // Served by the helper itself: still said as a file copy.
    QVERIFY(executable(QStringLiteral("helper"), "exit 0\n"));
    finished.clear();
    reported.clear();
    QVERIFY(launcher.copyFile(path));
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 8000);
    QCOMPARE(finished.first().at(0).toString(), QStringLiteral("omaroll"));
    QVERIFY(finished.first().at(1).toBool());
    QCOMPARE(reported.size(), 1);
    QCOMPARE(reported.first().first().toString(), QStringLiteral("Copied as a file"));
  }

  void clipboardHelperFallsBackToWlCopyWithoutDataControl() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString helper = QCoreApplication::applicationDirPath() + QStringLiteral("/omaroll");
    const QString path = dir.filePath(QStringLiteral("photo # ü.jpg"));
    QImage image(16, 12, QImage::Format_RGB32);
    image.fill(Qt::darkBlue);
    QVERIFY(image.save(path, "JPG"));

    // Without a Wayland display the helper says so, without a platform plugin.
    QProcess direct;
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.remove(QStringLiteral("WAYLAND_DISPLAY"));
    environment.remove(QStringLiteral("WAYLAND_SOCKET"));
    environment.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("no-such-platform"));
    direct.setProcessEnvironment(environment);
    direct.start(helper, {QString::fromLatin1(ClipboardServe::kOption), "image/jpeg", path});
    QVERIFY(direct.waitForFinished(5000));
    QCOMPARE(direct.exitCode(), ClipboardServe::kUnavailable);
    direct.start(helper, {QString::fromLatin1(ClipboardServe::kOption), "image/jpeg",
                          dir.filePath("missing.jpg")});
    QVERIFY(direct.waitForFinished(5000));
    QCOMPARE(direct.exitCode(), 1);
    direct.start(helper, {QString::fromLatin1(ClipboardServe::kOption)});
    QVERIFY(direct.waitForFinished(5000));
    QCOMPARE(direct.exitCode(), 2);

    // A display without ext-data-control (here, none at all) leaves the copy
    // to wl-copy with the file's own type.
    QFile tool(dir.filePath(QStringLiteral("wl-copy")));
    QVERIFY(tool.open(QIODevice::WriteOnly));
    tool.write("#!/bin/sh\n/bin/cat > '");
    tool.write(path.toUtf8());
    tool.write(".copied'\nprintf '%s\\n' \"$@\" > '");
    tool.write(path.toUtf8());
    tool.write(".args'\nexit 0\n");
    tool.close();
    QVERIFY(tool.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                QFileDevice::ExeOwner));
    const QByteArray previousPath = qgetenv("PATH");
    const QByteArray previousDisplay = qgetenv("WAYLAND_DISPLAY");
    const QByteArray previousSocket = qgetenv("WAYLAND_SOCKET");
    const auto restore = qScopeGuard([&] {
      qputenv("PATH", previousPath);
      previousDisplay.isNull() ? qunsetenv("WAYLAND_DISPLAY")
                               : qputenv("WAYLAND_DISPLAY", previousDisplay);
      if (!previousSocket.isNull()) qputenv("WAYLAND_SOCKET", previousSocket);
    });
    QVERIFY(qputenv("PATH", dir.path().toUtf8()));
    // Never a real compositor: the helper must not touch a live clipboard.
    QVERIFY(qputenv("WAYLAND_DISPLAY", dir.filePath("no-such-display").toUtf8()));
    qunsetenv("WAYLAND_SOCKET");
    ActionLauncher launcher;
    launcher.setClipboardHelper(helper);
    QSignalSpy finished(&launcher, &ActionLauncher::submissionFinished);
    QSignalSpy reported(&launcher, &ActionLauncher::reported);
    QSignalSpy failed(&launcher, &ActionLauncher::failed);
    QVERIFY(launcher.copyFile(path));
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 8000);
    QVERIFY2(finished.first().at(1).toBool(), qPrintable(finished.first().at(2).toString()));
    QCOMPARE(finished.first().at(0).toString(), QStringLiteral("wl-copy"));
    QCOMPARE(reported.size(), 1);
    QCOMPARE(failed.size(), 0);
    QFile arguments(path + QStringLiteral(".args"));
    QVERIFY(arguments.open(QIODevice::ReadOnly));
    QCOMPARE(arguments.readAll(), QByteArray("--type\nimage/jpeg\n"));
    QFile copied(path + QStringLiteral(".copied"));
    QVERIFY(copied.open(QIODevice::ReadOnly));
    QFile original(path);
    QVERIFY(original.open(QIODevice::ReadOnly));
    QCOMPARE(copied.readAll(), original.readAll());
  }

  // A copy that finishes late never replaces a newer one: a newer copy stops
  // the older helper or wl-copy at once, and nothing falls back to wl-copy.
  void olderCopyNeverOverwritesANewerOne() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto executable = [&](const QString& name, const QByteArray& body) {
      QFile file(dir.filePath(name));
      if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
      file.write("#!/bin/sh\n" + body);
      file.close();
      return file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                 QFileDevice::ExeOwner);
    };
    const QString log = dir.filePath(QStringLiteral("wl-copy.log"));
    const QString older = dir.filePath(QStringLiteral("older.jpg"));
    const QString olderPng = dir.filePath(QStringLiteral("older.png"));
    const QString newer = dir.filePath(QStringLiteral("newer.png"));
    QImage noise(64, 64, QImage::Format_RGB32);
    for (int y = 0; y < noise.height(); ++y)
      for (int x = 0; x < noise.width(); ++x) noise.setPixel(x, y, qRgb(x * 4, y * 4, (x * y) % 256));
    QVERIFY(noise.save(older, "JPG"));
    QVERIFY(noise.save(olderPng, "PNG"));
    QVERIFY(QImage(8, 8, QImage::Format_RGB32).save(newer, "PNG"));
    // wl-copy is slow for the older PNG only, as for a big file on slow storage,
    // and records what it put on the clipboard once it gets there.
    QVERIFY(executable(QStringLiteral("wl-copy"),
                       "copy=$(mktemp)\n/bin/cat > \"$copy\"\n"
                       "if cmp -s \"$copy\" '" + olderPng.toUtf8() + "'; then /bin/sleep 1; fi\n"
                       "printf '%s %s\\n' \"$2\" \"$(wc -c < \"$copy\")\" >> '" + log.toUtf8() + "'\n"
                       "rm -f \"$copy\"\n"));
    // The helper takes a second and then fails, unless it is stopped first.
    const QString survived = dir.filePath(QStringLiteral("helper-survived"));
    QVERIFY(executable(QStringLiteral("slow-helper"),
                       "/bin/sleep 1\n: > '" + survived.toUtf8() + "'\nexit 1\n"));
    const QByteArray previousPath = qgetenv("PATH");
    const QByteArray previousDisplay = qgetenv("WAYLAND_DISPLAY");
    const QByteArray previousSocket = qgetenv("WAYLAND_SOCKET");
    const auto restore = qScopeGuard([&] {
      qputenv("PATH", previousPath);
      previousDisplay.isNull() ? qunsetenv("WAYLAND_DISPLAY")
                               : qputenv("WAYLAND_DISPLAY", previousDisplay);
      if (!previousSocket.isNull()) qputenv("WAYLAND_SOCKET", previousSocket);
    });
    QVERIFY(qputenv("PATH", dir.path().toUtf8() + ":/usr/bin:/bin"));
    // Never a real compositor: the helper must not touch a live clipboard.
    QVERIFY(qputenv("WAYLAND_DISPLAY", dir.filePath("no-such-display").toUtf8()));
    qunsetenv("WAYLAND_SOCKET");
    const auto logged = [&] {
      QFile file(log);
      return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    };
    const QByteArray newerLine = "image/png " + QByteArray::number(QFileInfo(newer).size()) + "\n";

    ActionLauncher launcher;
    launcher.setClipboardHelper(dir.filePath(QStringLiteral("slow-helper")));
    QSignalSpy finished(&launcher, &ActionLauncher::submissionFinished);
    QSignalSpy failed(&launcher, &ActionLauncher::failed);

    // An older JPEG still in its helper.
    QVERIFY(launcher.copyFile(older));
    QElapsedTimer timer;
    timer.start();
    QVERIFY(launcher.copyFile(newer));
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 2, 5000);
    const auto helperResult = std::find_if(finished.cbegin(), finished.cend(), [](const auto& args) {
      return args.at(0).toString() == QStringLiteral("omaroll");
    });
    QVERIFY(helperResult != finished.cend());
    QVERIFY(!helperResult->at(1).toBool());
    // Stopped, not left to finish its second: it never got to its marker.
    QVERIFY2(timer.elapsed() < 900, qPrintable(QString::number(timer.elapsed())));
    QTest::qWait(1300);
    QVERIFY(!QFileInfo::exists(survived));
    QCOMPARE(finished.size(), 2);
    QCOMPARE(failed.size(), 0);
    QCOMPARE(logged(), newerLine);

    // An older PNG still in a slow wl-copy is stopped the same way.
    finished.clear();
    QFile::remove(log);
    QVERIFY(launcher.copyFile(olderPng));
    QTest::qWait(200);
    QVERIFY(launcher.copyFile(newer));
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 2, 5000);
    for (const auto& result : std::as_const(finished)) QCOMPARE(result.at(0).toString(), QStringLiteral("wl-copy"));
    QCOMPARE(std::count_if(finished.cbegin(), finished.cend(),
                           [](const auto& args) { return !args.at(1).toBool(); }), 1);
    QTest::qWait(1300);
    QCOMPARE(failed.size(), 0);
    QCOMPARE(logged(), newerLine);

    // Another app took the clipboard while the helper set up (exit 4): that
    // copy stands, with no fallback and no error.
    QVERIFY(executable(QStringLiteral("slow-helper"), "exit 4\n"));
    finished.clear();
    QFile::remove(log);
    QVERIFY(launcher.copyFile(older));
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 5000);
    QCOMPARE(finished.first().at(0).toString(), QStringLiteral("omaroll"));
    QVERIFY(!finished.first().at(1).toBool());
    QTest::qWait(300);
    QCOMPARE(failed.size(), 0);
    QCOMPARE(logged(), QByteArray());
  }

  void imageCopyTimeoutDoesNotConfirmSuccess() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("image.png"));
    QVERIFY(QImage(8, 8, QImage::Format_RGB32).save(path, "PNG"));
    QFile tool(dir.filePath(QStringLiteral("wl-copy")));
    QVERIFY(tool.open(QIODevice::WriteOnly));
    tool.write("#!/bin/sh\nexec /bin/sleep 10\n");
    tool.close();
    QVERIFY(tool.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                QFileDevice::ExeOwner));
    const QByteArray previousPath = qgetenv("PATH");
    const auto restore = qScopeGuard([&] { qputenv("PATH", previousPath); });
    QVERIFY(qputenv("PATH", dir.path().toUtf8()));
    ActionLauncher launcher;
    QSignalSpy finished(&launcher, &ActionLauncher::submissionFinished);
    QSignalSpy reported(&launcher, &ActionLauncher::reported);
    QSignalSpy failed(&launcher, &ActionLauncher::failed);
    QVERIFY(launcher.copyFile(path));
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 8000);
    QVERIFY(!finished.first().at(1).toBool());
    QCOMPARE(reported.size(), 0);
    QCOMPARE(failed.size(), 1);
    QVERIFY(failed.first().first().toString().contains(QStringLiteral("Timed out")));
  }

  void matteSaveSeparatesClipboardFailureAndRetriesWithoutAnotherCopy() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("photo # ü.png"));
    QImage image(120, 80, QImage::Format_RGB32);
    image.fill(Qt::darkCyan);
    QVERIFY(image.save(source, "PNG"));
    QFile original(source);
    QVERIFY(original.open(QIODevice::ReadOnly));
    const QByteArray originalBytes = original.readAll();
    original.close();
    const auto writeTool = [&](bool success) {
      QFile tool(dir.filePath(QStringLiteral("wl-copy")));
      if (!tool.open(QIODevice::WriteOnly)) return false;
      tool.write("#!/bin/sh\n/bin/sleep 0.2\n/bin/cat > /dev/null\n");
      tool.write(success ? "exit 0\n" : "echo selection-rejected >&2\nexit 9\n");
      tool.close();
      return tool.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                 QFileDevice::ExeOwner);
    };
    QVERIFY(writeTool(false));
    const QByteArray previousPath = qgetenv("PATH");
    const auto restore = qScopeGuard([&] { qputenv("PATH", previousPath); });
    QVERIFY(qputenv("PATH", dir.path().toUtf8()));
    MatteComposer composer;
    QSignalSpy saved(&composer, &MatteComposer::saved);
    QSignalSpy copied(&composer, &MatteComposer::copied);
    QSignalSpy composed(&composer, &MatteComposer::composed);
    QSignalSpy failed(&composer, &MatteComposer::failed);
    QSignalSpy finished(&composer, &MatteComposer::finished);
    QSignalSpy busy(&composer, &MatteComposer::busyChanged);
    bool heartbeat = false;
    QTimer::singleShot(10, &composer, [&] { heartbeat = composer.busy(); });
    composer.composeAndSave(source, MatteComposer::Slate, MatteComposer::Square, 0.07);
    QVERIFY(composer.busy());
    QCOMPARE(finished.size(), 0);
    composer.composeAndSave(source, MatteComposer::Pop, MatteComposer::Original, 0.1);
    QCOMPARE(failed.size(), 1); // duplicate request rejected while busy
    QTRY_VERIFY_WITH_TIMEOUT(heartbeat, 1000);
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 5000);
    QVERIFY(!composer.busy());
    QCOMPARE(busy.size(), 2);
    QCOMPARE(saved.size(), 1);
    QCOMPARE(copied.size(), 0);
    QCOMPARE(composed.size(), 0);
    QCOMPARE(failed.size(), 2);
    QVERIFY(failed.last().first().toString().contains(QStringLiteral("selection-rejected")));
    QVERIFY(finished.first().at(1).toBool());
    QVERIFY(!finished.first().at(2).toBool());
    const QString output = saved.first().first().toString();
    QCOMPARE(composer.lastOutputPath(), output);
    QVERIFY(!QImage(output).isNull());
    QVERIFY(writeTool(true));
    composer.retryCopy();
    QVERIFY(composer.busy());
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 2, 5000);
    QCOMPARE(copied.size(), 1);
    QCOMPARE(copied.first().first().toString(), output);
    QCOMPARE(saved.size(), 1);
    QCOMPARE(composed.size(), 0); // retry does not announce a new saved file
    QVERIFY(finished.last().at(1).toBool());
    QVERIFY(finished.last().at(2).toBool());
    QCOMPARE(QDir(dir.path()).entryList({QStringLiteral("*-matte*.png")}, QDir::Files).size(), 1);

    composer.composeAndSave(source, MatteComposer::None, MatteComposer::Original, 0.1);
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 3, 5000);
    QCOMPARE(composed.size(), 1);
    QCOMPARE(saved.size(), 2);
    QVERIFY(saved.last().first().toString().endsWith(QStringLiteral("-matte-2.png")));
    QCOMPARE(QImage(saved.last().first().toString()), image);
    QVERIFY(original.open(QIODevice::ReadOnly));
    QCOMPARE(original.readAll(), originalBytes);
    QFile::remove(composer.lastOutputPath());
    composer.retryCopy();
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 4, 5000);
    QVERIFY(!finished.last().at(1).toBool());
    QVERIFY(!finished.last().at(2).toBool());
  }

  void matteFailuresReleaseBusyAndDoNotPublishCopies() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    MatteComposer composer;
    QSignalSpy failed(&composer, &MatteComposer::failed);
    QSignalSpy finished(&composer, &MatteComposer::finished);
    QSignalSpy saved(&composer, &MatteComposer::saved);
    composer.retryCopy();
    QCOMPARE(failed.size(), 1);
    QVERIFY(!composer.busy());
    composer.composeAndSave(dir.filePath(QStringLiteral("missing.png")), MatteComposer::Slate,
                            MatteComposer::Original, 0.1);
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 3000);
    QVERIFY(!composer.busy());
    QVERIFY(!finished.first().at(1).toBool());
    QVERIFY(!finished.first().at(2).toBool());
    QFile unreadable(dir.filePath(QStringLiteral("bad.png")));
    QVERIFY(unreadable.open(QIODevice::WriteOnly));
    unreadable.write("not an image");
    unreadable.close();
    composer.composeAndSave(unreadable.fileName(), MatteComposer::Slate, MatteComposer::Original, 0.1);
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 2, 3000);
    QVERIFY(!composer.busy());
    QCOMPARE(saved.size(), 0);
    QVERIFY(composer.lastOutputPath().isEmpty());
    QCOMPARE(QDir(dir.path()).entryList({QStringLiteral("*-matte*.png")}, QDir::Files).size(), 0);
    composer.composeAndSave(unreadable.fileName(), -1, MatteComposer::Original, 0.1);
    QVERIFY(!composer.busy());
    QCOMPARE(failed.size(), 4);
  }

  void matteWorkersSurviveComposerDestructionAndReserveDistinctNames() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("photo.png"));
    QImage image(200, 100, QImage::Format_RGB32);
    image.fill(Qt::cyan);
    QVERIFY(image.save(source, "PNG"));
    QFile tool(dir.filePath(QStringLiteral("wl-copy")));
    QVERIFY(tool.open(QIODevice::WriteOnly));
    tool.write("#!/bin/sh\n/bin/cat > /dev/null\nexit 0\n");
    tool.close();
    QVERIFY(tool.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                QFileDevice::ExeOwner));
    const QByteArray previousPath = qgetenv("PATH");
    const auto restore = qScopeGuard([&] { qputenv("PATH", previousPath); });
    QVERIFY(qputenv("PATH", dir.path().toUtf8()));
    auto abandoned = std::make_unique<MatteComposer>();
    bool completed = false;
    connect(abandoned.get(), &MatteComposer::finished, this, [&] { completed = true; });
    abandoned->composeAndSave(source, MatteComposer::None, MatteComposer::Original, 0.1);
    abandoned.reset();
    MatteComposer live;
    QSignalSpy finished(&live, &MatteComposer::finished);
    live.composeAndSave(source, MatteComposer::None, MatteComposer::Original, 0.1);
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 5000);
    const QString first = dir.filePath(QStringLiteral("photo-matte.png"));
    const QString second = dir.filePath(QStringLiteral("photo-matte-2.png"));
    QTRY_VERIFY_WITH_TIMEOUT(!QImage(first).isNull() && !QImage(second).isNull(), 5000);
    // Await the value-only worker as well before destroying its temporary files.
    QVERIFY(QThreadPool::globalInstance()->waitForDone(5000));
    QVERIFY(!completed);
    QCOMPARE(QImage(first), image);
    QCOMPARE(QImage(second), image);
    QCOMPARE(QImage(source), image);
  }

  // --- Mattes -----------------------------------------------------------

  void hueExtractorFindsDominantColour() {
    QImage image(64, 64, QImage::Format_RGB32);
    image.fill(QColor::fromHsv(200, 200, 200));
    const int hue = HueExtractor::dominantHue(image);
    QVERIFY(hue >= 190 && hue <= 210);
  }

  void hueExtractorReportsGreyscaleHonestly() {
    QImage image(64, 64, QImage::Format_RGB32);
    image.fill(QColor(120, 120, 120));
    QCOMPARE(HueExtractor::dominantHue(image), -1);
    // Still hands back something usable rather than an invalid colour.
    QVERIFY(HueExtractor::dominantColor(image).isValid());
  }

  void composeGrowsTheCanvasAndKeepsTheCapture() {
    QImage source(200, 100, QImage::Format_RGB32);
    source.fill(QColor::fromHsv(30, 200, 200));

    const QImage result =
        MatteComposer::compose(source, MatteComposer::Adaptive, MatteComposer::Original, 0.10);
    QVERIFY(!result.isNull());
    // Padding has a 24 px floor, applied on both sides.
    QCOMPARE(result.width(), 200 + 2 * 24);
    QCOMPARE(result.height(), 100 + 2 * 24);
  }

  void composeNoneReturnsTheOriginal() {
    QImage source(40, 30, QImage::Format_RGB32);
    source.fill(Qt::magenta);
    const QImage result =
        MatteComposer::compose(source, MatteComposer::None, MatteComposer::Square, 0.2);
    QCOMPARE(result.size(), source.size());
  }

  void composeHonoursAspectWithoutCropping() {
    QImage source(100, 400, QImage::Format_RGB32);
    source.fill(QColor::fromHsv(280, 180, 180));

    const QImage result =
        MatteComposer::compose(source, MatteComposer::Deep, MatteComposer::Wide, 0.05);
    QVERIFY(!result.isNull());

    const qreal ratio = qreal(result.width()) / result.height();
    QVERIFY2(qAbs(ratio - 16.0 / 9.0) < 0.02, qPrintable(QString::number(ratio)));
    // The capture is tall, so the canvas had to grow sideways rather than crop.
    QVERIFY(result.width() >= source.width());
    QVERIFY(result.height() >= source.height());
  }

  void budgetScalingKeepsTheCaptureWholeAndProportioned() {
    // A tall scrolling screenshot at the largest padding stop, forced wide:
    // the canvas is shrunk to the budget, and the padding has to shrink with
    // it or the capture is cropped top and bottom.
    QImage tall(1080, 7000, QImage::Format_RGB32);
    tall.fill(QColor(255, 0, 255));
    const QImage result =
        MatteComposer::compose(tall, MatteComposer::Slate, MatteComposer::Wide, 0.18);
    QVERIFY(!result.isNull());

    int top = result.height();
    int bottom = -1;
    for (int y = 0; y < result.height(); ++y) {
      const QRgb pixel = result.pixel(result.width() / 2, y);
      if (qRed(pixel) > 200 && qGreen(pixel) < 80 && qBlue(pixel) > 200) {
        top = std::min(top, y);
        bottom = std::max(bottom, y);
      }
    }
    QVERIFY(bottom > top);
    // Not cropped: matte above and below the capture.
    QVERIFY(top > 0);
    QVERIFY(bottom < result.height() - 1);
    // Proportioned: the vertical padding is the requested 18% of the long
    // edge, which on this canvas is about 13% of its height either side.
    const qreal above = qreal(top) / result.height();
    const qreal below = qreal(result.height() - 1 - bottom) / result.height();
    QVERIFY2(above > 0.10 && above < 0.16, qPrintable(QString::number(above)));
    QVERIFY2(below > 0.10 && below < 0.16, qPrintable(QString::number(below)));
    // The capture keeps its own shape rather than becoming a sliver.
    int left = result.width();
    int right = -1;
    for (int x = 0; x < result.width(); ++x) {
      const QRgb pixel = result.pixel(x, result.height() / 2);
      if (qRed(pixel) > 200 && qGreen(pixel) < 80 && qBlue(pixel) > 200) {
        left = std::min(left, x);
        right = std::max(right, x);
      }
    }
    const qreal ratio = qreal(right - left + 1) / (bottom - top + 1);
    QVERIFY2(std::abs(ratio - 1080.0 / 7000.0) < 0.01, qPrintable(QString::number(ratio)));
  }

  void composeStaysWithinTheOutputBudget() {
    // A very tall capture forced into a wide aspect is the case that could
    // otherwise ask for a multi-gigabyte canvas.
    QImage source(400, 12000, QImage::Format_RGB32);
    source.fill(QColor::fromHsv(90, 180, 180));

    const QImage result =
        MatteComposer::compose(source, MatteComposer::Slate, MatteComposer::Social, 0.05);
    QVERIFY(!result.isNull());
    const qint64 pixels = qint64(result.width()) * result.height();
    QVERIFY2(pixels <= MatteComposer::kMaxOutputPixels, qPrintable(QString::number(pixels)));
  }

  void everyMatteProducesSomething() {
    QImage source(80, 60, QImage::Format_RGB32);
    source.fill(QColor::fromHsv(15, 190, 190));

    for (int matte = 0; matte < MatteComposer::MatteCount; ++matte) {
      const QImage result = MatteComposer::compose(source, static_cast<MatteComposer::Matte>(matte),
                                                   MatteComposer::Original, 0.08);
      QVERIFY2(!result.isNull(), qPrintable(QStringLiteral("matte %1 was null").arg(matte)));
    }
  }

  // --- Quick image corrections ------------------------------------------

  void correctionsRotateFlipCropAndResize() {
    QImage source(4, 2, QImage::Format_ARGB32);
    source.fill(Qt::transparent);
    // Distinct colours so a wrong turn or flip is visible.
    source.setPixelColor(0, 0, QColor(Qt::red));
    source.setPixelColor(3, 0, QColor(Qt::green));
    source.setPixelColor(0, 1, QColor(Qt::blue));
    source.setPixelColor(3, 1, QColor(Qt::yellow));

    // A clockwise quarter turn swaps the dimensions and carries the top-left
    // pixel to the top-right.
    ImageEditor::Transform turn;
    turn.quarterTurns = 1;
    const QImage turned = ImageEditor::apply(source, turn);
    QCOMPARE(turned.size(), QSize(2, 4));
    QCOMPARE(turned.pixelColor(1, 0), QColor(Qt::red));
    QCOMPARE(turned.pixelColor(1, 3), QColor(Qt::green));

    // Crop the turned frame, then resize to a fatter target: aspect is kept.
    turn.cropW = 1.0;
    turn.cropH = 0.5;
    turn.targetWidth = 10;
    turn.targetHeight = 10;
    const QImage cropped = ImageEditor::apply(source, turn);
    QCOMPARE(cropped.size(), QSize(10, 10));
    QCOMPARE(cropped.pixelColor(0, 0), QColor(Qt::blue));
    QCOMPARE(cropped.pixelColor(9, 0), QColor(Qt::red));

    // A horizontal flip mirrors left to right.
    ImageEditor::Transform mirror;
    mirror.flipHorizontal = true;
    const QImage flipped = ImageEditor::apply(source, mirror);
    QCOMPARE(flipped.pixelColor(0, 0), QColor(Qt::green));
    QCOMPARE(flipped.pixelColor(3, 0), QColor(Qt::red));
  }

  void privateCopiesNeverReplaceCollisionsOrCleanUpOtherFiles() {
    QTemporaryDir dir;
    const QString destination = dir.filePath(QStringLiteral("photo-edited.png"));
    {
      CopyOutput output(destination);
      QVERIFY(output.device());
      QCOMPARE(output.device()->write("our encoded image"), 17);
      QFile collision(destination);
      QVERIFY(collision.open(QIODevice::WriteOnly));
      collision.write("other application");
      collision.close();
      QCOMPARE(output.publish(), dir.filePath(QStringLiteral("photo-edited-2.png")));
    }
    QFile collision(destination);
    QVERIFY(collision.open(QIODevice::ReadOnly));
    QCOMPARE(collision.readAll(), QByteArray("other application"));
    collision.close();
    {
      CopyOutput failed(destination);
      QVERIFY(failed.device());
      failed.device()->write("partial");
      // Destruction of an unpublished output touches only the owned temp.
    }
    QVERIFY(collision.open(QIODevice::ReadOnly));
    QCOMPARE(collision.readAll(), QByteArray("other application"));
    QCOMPARE(QDir(dir.path()).entryList({QStringLiteral(".omaroll-copy-*")}, QDir::Dirs | QDir::Hidden).size(), 0);
  }

  void privateCopiesFallBackToNoReplaceRename_data() {
    QTest::addColumn<int>("linkError");
    QTest::addColumn<QString>("name");
    QTest::newRow("permission") << EPERM << QStringLiteral("photo.png");
    QTest::newRow("unsupported") << EOPNOTSUPP << QStringLiteral("photo.png");
    QTest::newRow("unimplemented") << ENOSYS << QStringLiteral("photo.png");
    QTest::newRow("link-limit-no-suffix") << EMLINK << QStringLiteral("photo");
    QTest::newRow("other-error-fails") << EACCES << QStringLiteral("photo.png");
  }

  void privateCopiesFallBackToNoReplaceRename() {
    QFETCH(int, linkError);
    QFETCH(QString, name);
    QTemporaryDir dir;
    const QString destination = dir.filePath(name);
    QFile collision(destination);
    QVERIFY(collision.open(QIODevice::WriteOnly));
    collision.write("other application");
    collision.close();
    // Inject the link failure, then exercise the real renameat2 syscall.
    static int injectedError;
    injectedError = linkError;
    const auto failLink = +[](int, const char*, int, const char*, int) {
      errno = injectedError;
      return -1;
    };
    QString published;
    {
      CopyOutput output(destination, failLink);
      QVERIFY(output.device());
      QCOMPARE(output.device()->write("our encoded image"), 17);
      published = output.publish();
      const QString numbered = name == QStringLiteral("photo") ? QStringLiteral("photo-2") : QStringLiteral("photo-2.png");
      QCOMPARE(published, linkError == EACCES ? QString() : dir.filePath(numbered));
    }
    if (!published.isEmpty()) {
      QFile file(published);
      QVERIFY(file.open(QIODevice::ReadOnly));
      QCOMPARE(file.readAll(), QByteArray("our encoded image"));
    }
    QVERIFY(collision.open(QIODevice::ReadOnly));
    QCOMPARE(collision.readAll(), QByteArray("other application"));
    QCOMPARE(QDir(dir.path()).entryList({QStringLiteral(".omaroll-copy-*")}, QDir::Dirs | QDir::Hidden).size(), 0);
  }

  void privateCopyFailsClosedWhenAnAncestorIsReplaced() {
    QTemporaryDir dir;
    const QString ancestor = dir.filePath(QStringLiteral("ancestor"));
    QVERIFY(QDir().mkpath(ancestor + QStringLiteral("/images")));
    const QString destination = ancestor + QStringLiteral("/images/photo-matte.png");
    {
      CopyOutput output(destination);
      QVERIFY(output.device());
      output.device()->write("our copy");
      QVERIFY(QDir().rename(ancestor, dir.filePath(QStringLiteral("old"))));
      QVERIFY(QDir().mkpath(ancestor + QStringLiteral("/images")));
      QFile collision(destination);
      QVERIFY(collision.open(QIODevice::WriteOnly));
      collision.write("replacement folder file");
      collision.close();
      QVERIFY(output.publish().isEmpty());
    }
    QFile collision(destination);
    QVERIFY(collision.open(QIODevice::ReadOnly));
    QCOMPARE(collision.readAll(), QByteArray("replacement folder file"));
    QCOMPARE(QDir(dir.filePath(QStringLiteral("old/images"))).entryList(QDir::Files | QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot).size(), 0);
  }

  void privateCopyCleanupDoesNotRemoveAReplacedTemporary() {
    QTemporaryDir dir;
    QString replaced;
    {
      CopyOutput output(dir.filePath(QStringLiteral("photo-edited.png")));
      QVERIFY(output.device());
      output.device()->write("our encoded image");
      const QStringList names = QDir(dir.path()).entryList({QStringLiteral(".omaroll-copy-*")}, QDir::Dirs | QDir::Hidden);
      QCOMPARE(names.size(), 1);
      replaced = dir.filePath(names.first() + QStringLiteral("/output"));
      QVERIFY(QFile::remove(replaced));
      QFile foreign(replaced);
      QVERIFY(foreign.open(QIODevice::WriteOnly));
      foreign.write("foreign temp");
      foreign.close();
      QVERIFY(output.publish().isEmpty());
    }
    QFile foreign(replaced);
    QVERIFY(foreign.open(QIODevice::ReadOnly));
    QCOMPARE(foreign.readAll(), QByteArray("foreign temp"));
  }

  void jpegtranWritesPrivatelyAndFailureLeavesNoPublishedPartial_data() {
    QTest::addColumn<bool>("success");
    QTest::newRow("collision-during-jpegtran") << true;
    QTest::newRow("interrupted-jpegtran") << false;
  }

  void jpegtranWritesPrivatelyAndFailureLeavesNoPublishedPartial() {
    QFETCH(bool, success);
    QTemporaryDir dir;
    const QByteArray previousPath = qgetenv("PATH");
    const auto restore = qScopeGuard([&] { qputenv("PATH", previousPath); });
    const QString destination = dir.filePath(QStringLiteral("photo-edited.jpg"));
    QFile helper(dir.filePath(QStringLiteral("jpegtran")));
    QVERIFY(helper.open(QIODevice::WriteOnly));
    helper.write("#!/bin/sh\nwhile test \"$1\" != -outfile; do shift; done\nout=$2\nsource=$3\n");
    helper.write("printf collision > \"${source%/*}/photo-edited.jpg\"\n");
    helper.write(success ? "cp \"$source\" \"$out\"\n" : "printf partial > \"$out\"\nexit 1\n");
    helper.close();
    QVERIFY(helper.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    QVERIFY(qputenv("PATH", dir.path().toUtf8() + ':' + previousPath));
    const QString source = dir.filePath(QStringLiteral("photo.jpg"));
    QImage picture(16, 16, QImage::Format_RGB32);
    picture.fill(Qt::red);
    QVERIFY(picture.save(source));
    {
      CopyOutput output(destination);
      QVERIFY(output.device());
      QVERIFY(output.encoderPath().startsWith(QStringLiteral("/proc/")));
      QCOMPARE(JpegTransform::apply(source, output.encoderPath(), 1, false, false) ==
                   JpegTransform::Result::Done,
               success);
      if (success) QCOMPARE(output.publish(), dir.filePath(QStringLiteral("photo-edited-2.jpg")));
    }
    QFile collision(destination);
    QVERIFY(collision.open(QIODevice::ReadOnly));
    QCOMPARE(collision.readAll(), QByteArray("collision"));
    QCOMPARE(QFileInfo::exists(dir.filePath(QStringLiteral("photo-edited-2.jpg"))), success);
    QCOMPARE(QDir(dir.path()).entryList({QStringLiteral(".omaroll-copy-*")}, QDir::Dirs | QDir::Hidden).size(), 0);
  }

  // The reviewer's check: every turn and flip the viewer can save, written
  // by jpegtran, is the picture apply() makes and the screen shows.
  void viewCopyMatchesApplyForEveryTurnAndFlip() {
    if (!JpegTransform::available()) QSKIP("jpegtran is not installed");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("grid.jpg"));
    QVERIFY(asymmetricGrey(QSize(64, 48)).save(source, "JPEG", 100));
    const QImage decoded = readUpright(source);
    int checked = 0;
    for (int turns = 0; turns < 4; ++turns) {
      for (const bool h : {false, true}) {
        for (const bool v : {false, true}) {
          if ((turns == 0 && !h && !v) || (turns == 2 && h && v)) continue;
          const QString label = QStringLiteral("turns %1 h %2 v %3").arg(turns).arg(h).arg(v);
          const ViewCopy copy = saveViewCopyAndWait(source, turns, h, v);
          QVERIFY2(copy.error.isEmpty(), qPrintable(label + u": "_s + copy.error));
          QVERIFY2(copy.note.isEmpty(), qPrintable(label + u": "_s + copy.note));
          ImageEditor::Transform transform;
          transform.quarterTurns = turns;
          transform.flipHorizontal = h;
          transform.flipVertical = v;
          const int difference = greyDifference(readUpright(copy.output), ImageEditor::apply(decoded, transform));
          QVERIFY2(difference <= 3, qPrintable(label + u": "_s + QString::number(difference)));
          QVERIFY(QFile::remove(copy.output));
          ++checked;
        }
      }
    }
    QCOMPARE(checked, 14);
  }

  // A phone photo's orientation tag is folded into the one lossless turn:
  // the copy looks as the view did, says upright, and keeps the camera, the
  // date taken and the rest of its EXIF.
  void viewCopyFoldsTheOrientationTagInAndKeepsExif() {
    if (!JpegTransform::available()) QSKIP("jpegtran is not installed");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QByteArray plain;
    {
      QBuffer buffer(&plain);
      QVERIFY(buffer.open(QIODevice::WriteOnly));
      QVERIFY(asymmetricGrey(QSize(64, 48)).save(&buffer, "JPEG", 100));
    }
    for (int orientation = 1; orientation <= 8; ++orientation) {
      const QString source = dir.filePath(QStringLiteral("tagged-%1.jpg").arg(orientation));
      {
        QFile file(source);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(withCameraExif(plain, quint16(orientation), QSize(64, 48)));
      }
      const QImage upright = readUpright(source);
      for (int turns = 0; turns < 4; ++turns) {
        for (const bool h : {false, true}) {
          if (turns == 0 && !h) continue;
          const QString label = QStringLiteral("orientation %1 turns %2 h %3").arg(orientation).arg(turns).arg(h);
          const ViewCopy copy = saveViewCopyAndWait(source, turns, h, false);
          QVERIFY2(copy.error.isEmpty(), qPrintable(label + u": "_s + copy.error));
          QVERIFY2(copy.note.isEmpty(), qPrintable(label + u": "_s + copy.note));
          QCOMPARE(QImageReader(copy.output).transformation(), QImageIOHandler::TransformationNone);
          ImageEditor::Transform transform;
          transform.quarterTurns = turns;
          transform.flipHorizontal = h;
          const QImage expected = ImageEditor::apply(upright, transform);
          const QImage saved = readUpright(copy.output);
          const int difference = greyDifference(saved, expected);
          QVERIFY2(difference <= 3, qPrintable(label + u": "_s + QString::number(difference)));
          const QByteArray bytes = readBytes(copy.output);
          QCOMPARE(exifLittle(bytes, kExifOrientation, 2), 1u);
          QCOMPARE(bytes.mid(bytes.indexOf(QByteArray("Exif\0\0", 6)) + kExifMake, 10), QByteArray("OmarollCam"));
          QCOMPARE(bytes.mid(bytes.indexOf(QByteArray("Exif\0\0", 6)) + kExifDate, 19),
                   QByteArray("2026:11:08 12:34:56"));
          QCOMPARE(exifLittle(bytes, kExifPixelX, 4), quint32(saved.width()));
          QCOMPARE(exifLittle(bytes, kExifPixelY, 4), quint32(saved.height()));
          // The embedded preview still shows the old orientation; unlinked.
          QCOMPARE(exifLittle(bytes, kExifNextIfd, 4), 0u);
          QVERIFY(QFile::remove(copy.output));
        }
      }
    }
  }

  // A size jpegtran cannot turn losslessly is re-encoded, and still keeps
  // the EXIF, marked upright, with the reason in the note.
  void reencodedViewCopyKeepsExif() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QByteArray plain;
    {
      QBuffer buffer(&plain);
      QVERIFY(buffer.open(QIODevice::WriteOnly));
      QVERIFY(asymmetricGrey(QSize(70, 50)).save(&buffer, "JPEG", 100));
    }
    const QString source = dir.filePath(QStringLiteral("partial.jpg"));
    {
      QFile file(source);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write(withCameraExif(plain, 6, QSize(70, 50)));
    }
    const ViewCopy copy = saveViewCopyAndWait(source, 1, false, false);
    QVERIFY2(copy.error.isEmpty(), qPrintable(copy.error));
    QVERIFY2(copy.note.startsWith(u"Re-encoded"_s), qPrintable(copy.note));
    QCOMPARE(QImageReader(copy.output).transformation(), QImageIOHandler::TransformationNone);
    ImageEditor::Transform transform;
    transform.quarterTurns = 1;
    const QImage saved = readUpright(copy.output);
    QCOMPARE(saved.size(), QSize(70, 50));
    const int difference = greyDifference(saved, ImageEditor::apply(readUpright(source), transform));
    QVERIFY2(difference <= 24, qPrintable(QString::number(difference)));
    const QByteArray bytes = readBytes(copy.output);
    QCOMPARE(exifLittle(bytes, kExifOrientation, 2), 1u);
    QCOMPARE(bytes.mid(bytes.indexOf(QByteArray("Exif\0\0", 6)) + kExifDate, 19),
             QByteArray("2026:11:08 12:34:56"));
    QCOMPARE(exifLittle(bytes, kExifPixelX, 4), 70u);
    QCOMPARE(exifLittle(bytes, kExifPixelY, 4), 50u);
  }

  // Only a -perfect refusal is blamed on the size; a damaged file or a
  // jpegtran that fails otherwise says so.
  void viewCopyNoteSaysWhyJpegtranFailed_data() {
    QTest::addColumn<QByteArray>("script");
    QTest::addColumn<QString>("note");
    QTest::newRow("not-perfect") << QByteArray("echo 'jpegtran: transformation is not perfect' >&2\nexit 1\n")
                                 << u"Re-encoded, since its size cannot be turned losslessly"_s;
    QTest::newRow("damaged") << QByteArray("echo 'Premature end of JPEG file' >&2\nexit 2\n")
                             << u"Re-encoded, since jpegtran could not turn it"_s;
    QTest::newRow("other-failure") << QByteArray("echo 'out of memory' >&2\nexit 1\n")
                                   << u"Re-encoded, since jpegtran could not turn it"_s;
  }

  void viewCopyNoteSaysWhyJpegtranFailed() {
    QFETCH(QByteArray, script);
    QFETCH(QString, note);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("photo.jpg"));
    QVERIFY(asymmetricGrey(QSize(64, 48)).save(source, "JPEG", 95));
    const FakeJpegtran fake(script);
    const ViewCopy copy = saveViewCopyAndWait(source, 1, false, false);
    QVERIFY2(copy.error.isEmpty(), qPrintable(copy.error));
    QCOMPARE(copy.note, note);
    QCOMPARE(readUpright(copy.output).size(), QSize(48, 64));
  }

  // A private picture's copy is just as private, whichever way it is written.
  void viewCopyKeepsThePrivateMode_data() {
    QTest::addColumn<QString>("name");
    QTest::addColumn<int>("mode");
    QTest::newRow("png-0600") << u"private.png"_s << 0600;
    QTest::newRow("jpeg-0600") << u"private.jpg"_s << 0600;
    QTest::newRow("jpeg-0400") << u"readonly.jpg"_s << 0400;
  }

  void viewCopyKeepsThePrivateMode() {
    QFETCH(QString, name);
    QFETCH(int, mode);
    if (name.endsWith(u".jpg"_s) && !JpegTransform::available()) QSKIP("jpegtran is not installed");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(name);
    QVERIFY(asymmetricGrey(QSize(64, 48)).save(source, nullptr, 95));
    QCOMPARE(::chmod(QFile::encodeName(source).constData(), mode_t(mode)), 0);
    const mode_t mask = ::umask(0);
    ::umask(mask);
    const ViewCopy copy = saveViewCopyAndWait(source, 1, false, false);
    QVERIFY2(copy.error.isEmpty(), qPrintable(copy.error));
    QVERIFY2(copy.note.isEmpty(), qPrintable(copy.note));
    struct stat info {};
    QCOMPARE(::stat(QFile::encodeName(copy.output).constData(), &info), 0);
    QCOMPARE(int(info.st_mode & 0777), int(mode & ~mask & 0666));
  }

  // A lossless WebP stays lossless, pixel for pixel.
  void viewCopyOfALosslessWebpStaysLossless() {
    if (!QImageWriter::supportedImageFormats().contains("webp")) QSKIP("no WebP writer");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("lossless.webp"));
    QImage picture(60, 40, QImage::Format_RGB32);
    for (int y = 0; y < 40; ++y)
      for (int x = 0; x < 60; ++x) picture.setPixel(x, y, qRgb(x * 4, y * 6, (x * y) % 256));
    {
      QImageWriter writer(source, "webp");
      writer.setQuality(100);
      QVERIFY(writer.write(picture));
    }
    QCOMPARE(readBytes(source).mid(12, 4), QByteArray("VP8L"));
    const ViewCopy copy = saveViewCopyAndWait(source, 1, false, false);
    QVERIFY2(copy.error.isEmpty(), qPrintable(copy.error));
    QVERIFY(copy.output.endsWith(u"-edited.webp"_s));
    QCOMPARE(readBytes(copy.output).mid(12, 4), QByteArray("VP8L"));
    ImageEditor::Transform transform;
    transform.quarterTurns = 1;
    QCOMPARE(QImage(copy.output).convertToFormat(QImage::Format_RGB32),
             ImageEditor::apply(QImage(source).convertToFormat(QImage::Format_RGB32), transform));
  }

  // A format Qt cannot write is saved as PNG, and the note says so.
  void viewCopyNotesAChangedFormat() {
    if (QImageWriter::supportedImageFormats().contains("gif")) QSKIP("this Qt writes GIF");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("still.gif"));
    {
      QFile file(source);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write(QByteArray::fromBase64("R0lGODdhAgABAIEAAP8AAAAA/wAAAAAAACwAAAAAAgABAAAIBQABBAgIADs="));
    }
    QVERIFY2(!QImage(source).isNull(), "the GIF fixture does not decode");
    const ViewCopy copy = saveViewCopyAndWait(source, 1, false, false);
    QVERIFY2(copy.error.isEmpty(), qPrintable(copy.error));
    QVERIFY2(copy.output.endsWith(u"still-edited.png"_s), qPrintable(copy.output));
    QCOMPARE(copy.note, u"Saved as PNG, since GIF files cannot be written here"_s);
  }

  // EXIF that a format's encoder cannot write is said to be left out.
  void viewCopyNotesMetadataItCannotKeep() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("tagged.png"));
    QByteArray png;
    {
      QBuffer buffer(&png);
      QVERIFY(buffer.open(QIODevice::WriteOnly));
      QVERIFY(asymmetricGrey(QSize(20, 10)).save(&buffer, "PNG"));
    }
    const QByteArray body = QByteArray("eXIf") + QByteArray("MM\0\x2A\0\0\0\x08\0\0\0\0\0\0", 14);
    QByteArray chunk;
    const quint32 length = quint32(body.size() - 4);
    const quint32 crc = pngCrc(body);
    for (int i = 3; i >= 0; --i) chunk.append(char((length >> (8 * i)) & 0xFF));
    chunk.append(body);
    for (int i = 3; i >= 0; --i) chunk.append(char((crc >> (8 * i)) & 0xFF));
    {
      QFile file(source);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write(png.left(33) + chunk + png.mid(33)); // after IHDR
    }
    QVERIFY(!QImage(source).isNull());
    const ViewCopy copy = saveViewCopyAndWait(source, 1, false, false);
    QVERIFY2(copy.error.isEmpty(), qPrintable(copy.error));
    QCOMPARE(copy.note, u"Its EXIF metadata was not copied"_s);
    QCOMPARE(saveViewCopyAndWait(dir.filePath(QStringLiteral("tagged-edited.png")), 1, false, false).note,
             QString());
  }

  // Damaged EXIF is left alone: every truncation and a wild offset read
  // nothing outside the segment.
  // The date a JPEG was taken, read from its EXIF without decoding:
  // DateTimeOriginal, and nothing from a JPEG without EXIF.
  void jpegExifReadsTheDateTaken() {
    QByteArray plain;
    {
      QBuffer buffer(&plain);
      QVERIFY(buffer.open(QIODevice::WriteOnly));
      QVERIFY(asymmetricGrey(QSize(16, 16)).save(&buffer, "JPEG"));
    }
    QVERIFY(!JpegExif::dateTaken(plain).isValid());
    const QByteArray tagged = withCameraExif(plain, 1, QSize(16, 16));
    QCOMPARE(JpegExif::dateTaken(tagged), QDateTime(QDate(2026, 11, 8), QTime(12, 34, 56)));
    // Only the start of the file is needed.
    QCOMPARE(JpegExif::dateTaken(tagged.left(200)), QDateTime(QDate(2026, 11, 8), QTime(12, 34, 56)));
    QByteArray garbled = tagged;
    garbled.replace(QByteArray("2026:11:08 12:34:56"), QByteArray("not a date at all!!"));
    QVERIFY(!JpegExif::dateTaken(garbled).isValid());
  }

  // The viewer's folder orders: by name, the date taken (EXIF, then a
  // capture's timestamped name, then the modified time), modified and size,
  // each reversible, ties kept in name order.
  void viewerSortOrdersAFolder() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QByteArray plain;
    {
      QBuffer buffer(&plain);
      QVERIFY(buffer.open(QIODevice::WriteOnly));
      QVERIFY(asymmetricGrey(QSize(16, 16)).save(&buffer, "JPEG"));
    }
    const QByteArray taken2026 = withCameraExif(plain, 1, QSize(16, 16));
    QByteArray taken2020 = taken2026;
    taken2020.replace(QByteArray("2026:11:08 12:34:56"), QByteArray("2020:01:02 03:04:05"));
    const QString a = dir.filePath(QStringLiteral("a.jpg"));
    const QString b = dir.filePath(QStringLiteral("b.jpg"));
    const QString c = dir.filePath(QStringLiteral("c.png"));
    const QString d = dir.filePath(QStringLiteral("screenshot-2019-05-06_07-08-09.png"));
    const QString e = dir.filePath(QStringLiteral("e.png"));
    const auto write = [](const QString& path, const QByteArray& bytes) {
      QFile file(path);
      return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
    };
    QVERIFY(write(a, taken2026));
    QVERIFY(write(b, taken2020 + QByteArray(100, '\0')));
    // Three pictures of one size, smaller than either JPEG.
    QImage dot(1, 1, QImage::Format_RGB32);
    dot.fill(Qt::red);
    for (const QString& path : {c, d, e}) QVERIFY(dot.save(path));
    QVERIFY(QFileInfo(c).size() < QFileInfo(a).size());
    const QDateTime base(QDate(2023, 6, 1), QTime(12, 0));
    for (const auto& [path, days] : {std::pair{a, 1}, std::pair{b, 5}, std::pair{c, 2}, std::pair{d, 4}, std::pair{e, 2}}) {
      QFile file(path);
      QVERIFY(file.open(QIODevice::ReadWrite));
      QVERIFY(file.setFileTime(base.addDays(days), QFileDevice::FileModificationTime));
    }
    QCOMPARE(ViewerSort::dateTaken(a), QDateTime(QDate(2026, 11, 8), QTime(12, 34, 56)));
    QCOMPARE(ViewerSort::dateTaken(d), QDateTime(QDate(2019, 5, 6), QTime(7, 8, 9)));
    QCOMPARE(ViewerSort::dateTaken(c), base.addDays(2));

    const QStringList names = ViewerSession::siblings(dir.path());
    QCOMPARE(names, (QStringList{a, b, c, e, d}));
    QCOMPARE(ViewerSort::sorted(names, QStringLiteral("name"), false), names);
    QCOMPARE(ViewerSort::sorted(names, QStringLiteral("name"), true), (QStringList{d, e, c, b, a}));
    // The capture name, then EXIF, then the modified time for the rest.
    QCOMPARE(ViewerSort::sorted(names, QStringLiteral("taken"), false), (QStringList{d, b, c, e, a}));
    QCOMPARE(ViewerSort::sorted(names, QStringLiteral("modified"), false), (QStringList{a, c, e, d, b}));
    QCOMPARE(ViewerSort::sorted(names, QStringLiteral("modified"), true), (QStringList{b, d, e, c, a}));
    QCOMPARE(ViewerSort::sorted(names, QStringLiteral("size"), false), (QStringList{c, e, d, a, b}));
    QCOMPARE(ViewerSession::siblings(dir.path(), {}, nullptr, QStringLiteral("size"), true),
             (QStringList{b, a, d, e, c}));

    // A session lists the folder in its order and keeps the opened file.
    ViewerSession session;
    session.setSortOrder(QStringLiteral("size"));
    session.open({e});
    QTRY_COMPARE(session.sequence(), (QStringList{c, e, d, a, b}));
    QCOMPARE(session.path(), e);
    session.setSortOrder(QStringLiteral("nonsense"));
    QCOMPARE(session.sortOrder(), QStringLiteral("size"));
    session.setSortReversed(true);
    QTRY_COMPARE(session.sequence(), (QStringList{b, a, d, e, c}));
    QCOMPARE(session.path(), e);
    QVERIFY(session.step(1));
    QCOMPARE(session.path(), c);
  }

  // Moving a file never replaces another, whichever way the filesystem lets
  // it move: renameat2, a hard link, or (another device, FUSE, gvfs) a copy
  // and the original removed, keeping a read-only file's mode and time.
  // A rename in place on a mount without RENAME_NOREPLACE or hard links
  // renames rather than copying on the GUI thread, and still refuses a
  // taken name.
  void renameInPlaceWithoutLinksRenamesInsteadOfCopying() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString from = dir.filePath(QStringLiteral("from.jpg"));
    const QString to = dir.filePath(QStringLiteral("to.jpg"));
    const QString taken = dir.filePath(QStringLiteral("taken.jpg"));
    for (const QString& path : {from, taken}) {
      QFile file(path);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write(path == from ? QByteArray("picture") : QByteArray("occupant"));
    }
    struct stat before {};
    QVERIFY(::stat(QFile::encodeName(from).constData(), &before) == 0);
    ActionLauncher::setRelocationFaultsForTesting(ActionLauncher::FaultNoReplace | ActionLauncher::FaultNoLink |
                                                  ActionLauncher::FaultKeepOriginal);
    const auto restore = qScopeGuard([] { ActionLauncher::setRelocationFaultsForTesting(0); });

    QVERIFY(!ActionLauncher::relocateEntry(from, taken, false));
    QCOMPARE(readBytes(taken), QByteArray("occupant"));
    // FaultKeepOriginal would fail a copy; a rename does not remove anything.
    QVERIFY(ActionLauncher::relocateEntry(from, to, false));
    QVERIFY(!QFileInfo::exists(from));
    struct stat after {};
    QVERIFY(::stat(QFile::encodeName(to).constData(), &after) == 0);
    QCOMPARE(after.st_ino, before.st_ino);
  }

  void relocationNeverReplacesAndKeepsTheFileWhicheverWayItMoves_data() {
    QTest::addColumn<int>("faults");
    QTest::newRow("rename") << 0;
    QTest::newRow("link") << int(ActionLauncher::FaultNoReplace);
    QTest::newRow("copy-without-links") << int(ActionLauncher::FaultNoReplace | ActionLauncher::FaultNoLink);
    QTest::newRow("cross-device") << int(ActionLauncher::FaultCrossDevice);
  }

  void relocationNeverReplacesAndKeepsTheFileWhicheverWayItMoves() {
    QFETCH(int, faults);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString from = dir.filePath(QStringLiteral("from.jpg"));
    const QString to = dir.filePath(QStringLiteral("to.jpg"));
    const QString taken = dir.filePath(QStringLiteral("taken.jpg"));
    const QByteArray bytes = QByteArray(300000, 'x') + "end";
    for (const QString& path : {from, taken}) {
      QFile file(path);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write(path == from ? bytes : QByteArray("occupant"));
    }
    const QDateTime modified(QDate(2021, 4, 5), QTime(6, 7, 8));
    {
      QFile file(from);
      QVERIFY(file.open(QIODevice::ReadWrite));
      QVERIFY(file.setFileTime(modified, QFileDevice::FileModificationTime));
    }
    QVERIFY(::chmod(QFile::encodeName(from).constData(), 0444) == 0);
    ActionLauncher::setRelocationFaultsForTesting(faults);
    const auto restore = qScopeGuard([] { ActionLauncher::setRelocationFaultsForTesting(0); });

    // A taken name is refused, both files as they were.
    QVERIFY(!ActionLauncher::relocateEntry(from, taken));
    QCOMPARE(readBytes(from), bytes);
    QCOMPARE(readBytes(taken), QByteArray("occupant"));

    QVERIFY(ActionLauncher::relocateEntry(from, to));
    QVERIFY(!QFileInfo::exists(from));
    QCOMPARE(readBytes(to), bytes);
    QCOMPARE(QFileInfo(to).lastModified(), modified);
    struct stat moved {};
    QVERIFY(::stat(QFile::encodeName(to).constData(), &moved) == 0);
    QCOMPARE(int(moved.st_mode & 0777), 0444);
  }

  // A copy whose original cannot be removed is taken back: one file, the
  // original, and nothing half-moved left behind.
  void aFailedRemoveAfterACopyLeavesOnlyTheOriginal() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString from = dir.filePath(QStringLiteral("from.png"));
    const QString to = dir.filePath(QStringLiteral("to.png"));
    {
      QFile file(from);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write(QByteArray(5000, 'p'));
    }
    ActionLauncher::setRelocationFaultsForTesting(ActionLauncher::FaultCrossDevice | ActionLauncher::FaultKeepOriginal);
    const auto restore = qScopeGuard([] { ActionLauncher::setRelocationFaultsForTesting(0); });
    QVERIFY(!ActionLauncher::relocateEntry(from, to));
    QCOMPARE(readBytes(from), QByteArray(5000, 'p'));
    QVERIFY(!QFileInfo::exists(to));
    // So is one whose new folder cannot be synced, before the original goes.
    ActionLauncher::setRelocationFaultsForTesting(ActionLauncher::FaultCrossDevice | ActionLauncher::FaultNoFolderSync);
    QVERIFY(!ActionLauncher::relocateEntry(from, to));
    QCOMPARE(readBytes(from), QByteArray(5000, 'p'));
    QVERIFY(!QFileInfo::exists(to));
    // A link is never copied in place of moving it.
    ActionLauncher::setRelocationFaultsForTesting(ActionLauncher::FaultCrossDevice);
    const QString link = dir.filePath(QStringLiteral("link.png"));
    QVERIFY(QFile::link(from, link));
    QVERIFY(!ActionLauncher::relocateEntry(link, to));
    QVERIFY(QFileInfo(link).isSymLink());
    QVERIFY(!QFileInfo::exists(to));
  }

  // The checkerboard tile: two colours, a cell a side, the same square in
  // opposite corners, from the provider's URL or straight from tile().
  void checkerTileHasTwoColoursInOppositeCorners() {
    CheckerProvider provider;
    QSize size;
    const QImage image = provider.requestImage(QStringLiteral("202020/404040/8"), &size, {});
    QCOMPARE(size, QSize(16, 16));
    QCOMPARE(image.size(), QSize(16, 16));
    QCOMPARE(image.pixelColor(0, 0), QColor(0x40, 0x40, 0x40));
    QCOMPARE(image.pixelColor(15, 15), QColor(0x40, 0x40, 0x40));
    QCOMPARE(image.pixelColor(8, 0), QColor(0x20, 0x20, 0x20));
    QCOMPARE(image.pixelColor(0, 8), QColor(0x20, 0x20, 0x20));
    QCOMPARE(image.pixelColor(7, 7), QColor(0x40, 0x40, 0x40));
    // Nonsense is still a tile rather than nothing.
    QCOMPARE(provider.requestImage(QStringLiteral("nope"), &size, {}).size(), QSize(16, 16));
    QCOMPARE(CheckerProvider::tile(Qt::white, Qt::black, 1000).size(), QSize(128, 128));
  }

  // A JPEG's date is read once, until its size or modified time changes.
  void dateTakenIsReadOncePerVersion() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QByteArray plain;
    {
      QBuffer buffer(&plain);
      QVERIFY(buffer.open(QIODevice::WriteOnly));
      QVERIFY(asymmetricGrey(QSize(16, 16)).save(&buffer, "JPEG"));
    }
    const QByteArray first = withCameraExif(plain, 1, QSize(16, 16));
    QByteArray second = first;
    second.replace(QByteArray("2026:11:08 12:34:56"), QByteArray("2001:02:03 04:05:06"));
    const QString path = dir.filePath(QStringLiteral("photo.jpg"));
    const QDateTime stamp(QDate(2024, 1, 1), QTime(9, 0));
    const auto write = [&](const QByteArray& bytes, const QDateTime& when) {
      QFile file(path);
      QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
      file.write(bytes);
      // Written out first, or closing would move the time on again.
      QVERIFY(file.flush());
      QVERIFY(file.setFileTime(when, QFileDevice::FileModificationTime));
    };
    write(first, stamp);
    const quint64 before = ViewerSort::readCount.load();
    QCOMPARE(ViewerSort::dateTaken(path), QDateTime(QDate(2026, 11, 8), QTime(12, 34, 56)));
    QCOMPARE(ViewerSort::readCount.load(), before + 1);
    for (int i = 0; i < 3; ++i) (void)ViewerSort::dateTaken(path);
    QCOMPARE(ViewerSort::readCount.load(), before + 1);
    // Same size and time: still the remembered date, nothing read.
    write(second, stamp);
    QCOMPARE(ViewerSort::dateTaken(path), QDateTime(QDate(2026, 11, 8), QTime(12, 34, 56)));
    QCOMPARE(ViewerSort::readCount.load(), before + 1);
    // A new modified time is a new version.
    write(second, stamp.addSecs(60));
    QCOMPARE(ViewerSort::dateTaken(path), QDateTime(QDate(2001, 2, 3), QTime(4, 5, 6)));
    QCOMPARE(ViewerSort::readCount.load(), before + 2);
  }

  // Coordinates from ImageMagick's EXIF fields and ffprobe's ISO 6709 tag,
  // as decimal "latitude, longitude", with a line in the details.
  void mediaDetailsReadTheLocation() {
    const QByteArray north = "JPEG\n\n\n\n\n\n\n\n\n\n8\nsRGB\n"
                             "47/1, 36/1, 2232/100\nN\n122/1, 19/1, 5556/100\nW\n";
    QCOMPARE(MediaInspector::imageCoordinates(north), QStringLiteral("47.6062, -122.3321"));
    QVERIFY(MediaInspector::parseImage(north).contains(QStringLiteral("Location  ·  47.6062, -122.3321")));
    const QByteArray south = "JPEG\n\n\n\n\n\n\n\n\n\n8\nsRGB\n33/1,52/1,0/1\nS\n151/1,12/1,36/1\nE\n";
    QCOMPARE(MediaInspector::imageCoordinates(south), QStringLiteral("-33.866667, 151.21"));
    // No fix, no fields, or nonsense: nothing.
    QVERIFY(MediaInspector::imageCoordinates("JPEG\n\n\n\n\n\n\n\n\n\n8\nsRGB\n0/1, 0/1, 0/1\nN\n0/1, 0/1, 0/1\nE\n").isEmpty());
    QVERIFY(MediaInspector::imageCoordinates("JPEG\n2020:05:06 07:08:09\n").isEmpty());
    QVERIFY(MediaInspector::imageCoordinates("JPEG\n\n\n\n\n\n\n\n\n\n8\nsRGB\n95/1\nN\n10/1\nE\n").isEmpty());
    QVERIFY(MediaInspector::imageCoordinates("JPEG\n\n\n\n\n\n\n\n\n\n8\nsRGB\nfar\nN\naway\nE\n").isEmpty());
    for (const QString& line : MediaInspector::parseImage("JPEG\n2020:05:06 07:08:09\n"))
      QVERIFY(!line.startsWith(QStringLiteral("Location")));

    QCOMPARE(MediaInspector::videoCoordinates(R"({"format":{"tags":{"location":"+47.6062-122.3321/"}}})"),
             QStringLiteral("47.6062, -122.3321"));
    // Videos get the same line in their details.
    QVERIFY(MediaInspector::parseVideo(R"({"streams":[{"codec_type":"video","codec_name":"h264"}],
                                           "format":{"tags":{"location":"+47.6062-122.3321/"}}})",
                                       QStringLiteral("mp4"))
                .contains(QStringLiteral("Location  ·  47.6062, -122.3321")));
    QCOMPARE(MediaInspector::videoCoordinates(
                 R"({"format":{"tags":{"com.apple.quicktime.location.ISO6709":"-33.8667+151.2100+012.000/"}}})"),
             QStringLiteral("-33.8667, 151.21"));
    QVERIFY(MediaInspector::videoCoordinates(R"({"format":{"tags":{}}})").isEmpty());
    QVERIFY(MediaInspector::videoCoordinates("not json").isEmpty());
    QCOMPARE(MediaInspector::coordinateText(0.5, -0.0), QStringLiteral("0.5, 0"));
    QVERIFY(MediaInspector::coordinateText(91, 0).isEmpty());
  }

  void jpegExifToleratesDamagedSegments() {
    QByteArray plain;
    {
      QBuffer buffer(&plain);
      QVERIFY(buffer.open(QIODevice::WriteOnly));
      QVERIFY(asymmetricGrey(QSize(16, 16)).save(&buffer, "JPEG"));
    }
    const QByteArray tagged = withCameraExif(plain, 6, QSize(16, 16));
    for (qsizetype length = 0; length <= tagged.size(); ++length) {
      QByteArray cut = tagged.left(length);
      JpegExif::normalize(cut, QSize(16, 16));
      (void)JpegExif::dateTaken(cut);
      (void)JpegExif::metadataSegments(cut);
      (void)JpegExif::withSegments(cut, QByteArray("\xFF\xFE\x00\x04hi", 6));
    }
    QByteArray wild = tagged;
    const qsizetype base = wild.indexOf(QByteArray("Exif\0\0", 6)) + 6;
    for (int i = 0; i < 4; ++i) wild[base + 4 + i] = char(0xF0);       // IFD0 offset
    QVERIFY(JpegExif::normalize(wild, QSize(16, 16)));
    QByteArray wildExif = tagged;
    for (int i = 0; i < 4; ++i) wildExif[base + 8 + 2 + 24 + 8 + i] = char(0xFE); // EXIF IFD offset
    QVERIFY(JpegExif::normalize(wildExif, QSize(16, 16)));
    QCOMPARE(exifLittle(wildExif, kExifOrientation, 2), 1u);
    QByteArray none = plain;
    QVERIFY(!JpegExif::normalize(none, QSize(16, 16)));
    QCOMPARE(none, plain);
  }

  // Dropped folders are the folders the library stores; many skipped names
  // are counted rather than listed.
  void droppedFoldersAreCanonicalAndSkippedNamesCapped() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString real = QFileInfo(dir.path()).canonicalFilePath() + u"/real"_s;
    const QString link = QFileInfo(dir.path()).canonicalFilePath() + u"/link"_s;
    QVERIFY(QDir().mkpath(real));
    QVERIFY(QFile::link(real, link));
    const FileDrag::Sorted sorted = FileDrag::sort({QUrl::fromLocalFile(link)});
    QCOMPARE(sorted.folders, QStringList{real});
    QCOMPARE(FileDrag::skippedNote({u"a"_s, u"b"_s}), u"Skipped: a, b"_s);
    QCOMPARE(FileDrag::skippedNote({u"1"_s, u"2"_s, u"3"_s, u"4"_s, u"5"_s, u"6"_s}),
             u"Skipped: 1, 2, 3, 4, 5, 6"_s);
    QCOMPARE(FileDrag::skippedNote({u"1"_s, u"2"_s, u"3"_s, u"4"_s, u"5"_s, u"6"_s, u"7"_s}),
             u"Skipped: 1, 2, 3, 4, 5 and 2 more"_s);
  }

  void correctionsSaveAsCopyKeepsTheOriginal() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("photo.png"));
    QImage image(6, 4, QImage::Format_RGB32);
    image.fill(Qt::darkCyan);
    QVERIFY(image.save(source, "PNG"));
    QFile original(source);
    QVERIFY(original.open(QIODevice::ReadOnly));
    const QByteArray originalBytes = original.readAll();
    original.close();

    ImageEditor editor;
    QSignalSpy saved(&editor, &ImageEditor::saved);
    QSignalSpy failed(&editor, &ImageEditor::failed);
    editor.saveCopy(source, 1, false, false, 0, 0, 0, 1, 1, 0, 0);
    QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 15000);
    QCOMPARE(failed.size(), 0);
    const QString output = saved.first().first().toString();
    QVERIFY(output.endsWith(QStringLiteral("-edited.png")));
    QVERIFY(QFileInfo::exists(output));
    // The corner was at (0,0) on a 6x4; turned clockwise it is 4x6 and the
    // top-left corner moved to the top-right.
    QCOMPARE(QImage(output).size(), QSize(4, 6));

    // The original is byte-for-byte untouched.
    QFile verify(source);
    QVERIFY(verify.open(QIODevice::ReadOnly));
    QCOMPARE(verify.readAll(), originalBytes);

    // A second correction of the same file makes its own numbered copy.
    QSignalSpy savedAgain(&editor, &ImageEditor::saved);
    editor.saveCopy(source, 0, false, false, 0, 0, 0, 1, 1, 0, 0);
    QTRY_COMPARE_WITH_TIMEOUT(savedAgain.size(), 1, 15000);
    QVERIFY(savedAgain.first().first().toString().endsWith(QStringLiteral("-edited-2.png")));
  }

  void correctionsCarryTheColourProfile() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("wide.png"));
    QImage image(8, 8, QImage::Format_RGB32);
    image.fill(QColor(10, 20, 30));
    const QColorSpace space(QColorSpace::DisplayP3);
    image.setColorSpace(space);
    QVERIFY(image.save(source, "PNG"));

    ImageEditor editor;
    QSignalSpy saved(&editor, &ImageEditor::saved);
    editor.saveCopy(source, 0, true, false, 0, 0, 0, 1, 1, 0, 0);
    QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 15000);
    QCOMPARE(saved.size(), 1);
    const QImage result(saved.first().first().toString());
    QVERIFY(!result.isNull());
    QVERIFY2(result.colorSpace().isValid(), "the copy lost its colour profile");
    QCOMPARE(result.colorSpace(), space);
  }

  void correctionsRefuseAMissingFile() {
    ImageEditor editor;
    QSignalSpy failed(&editor, &ImageEditor::failed);
    editor.saveCopy(QStringLiteral("/tmp/omaroll-does-not-exist-9e8a.png"), 0, false, false, 0, 0, 0,
                    1, 1, 0, 0);
    QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 1, 5000);
    QVERIFY(!failed.first().first().toString().isEmpty());
  }

  void correctionsReportTheOrientedSize() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("plain.png"));
    QVERIFY(QImage(7, 3, QImage::Format_RGB32).save(source, "PNG"));
    ImageEditor editor;
    QCOMPARE(editor.orientedSize(source), QSize(7, 3));
    QCOMPARE(editor.orientedSize(dir.filePath(QStringLiteral("missing.png"))), QSize());
  }

  void transparencySurvivesACorrectionCopy() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("alpha.png"));
    QImage image(40, 20, QImage::Format_ARGB32);
    image.fill(Qt::transparent);
    for (int y = 0; y < image.height(); ++y) {
      for (int x = 0; x < image.width() / 2; ++x) {
        image.setPixelColor(x, y, QColor(255, 0, 0, 255));
      }
    }
    QVERIFY(image.save(source, "PNG"));

    ImageEditor editor;
    QSignalSpy saved(&editor, &ImageEditor::saved);
    editor.saveCopy(source, 0, false, false, 0.0, 0, 0, 1, 1, 0, 0);
    QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 15000);
    const QImage copy(saved.first().first().toString());
    QVERIFY(copy.hasAlphaChannel());
    QCOMPARE(copy.pixelColor(5, 10).alpha(), 255);
    QCOMPARE(copy.pixelColor(35, 10).alpha(), 0);
  }

  void largeImageResizeStaysWithinTheBudget() {
    // A 400-megapixel request must be clamped, and the aspect ratio kept.
    QImage large(6000, 4000, QImage::Format_RGB32);
    large.fill(Qt::black);
    ImageEditor::Transform transform;
    transform.targetWidth = 20000;
    transform.targetHeight = 20000;
    const QImage result = ImageEditor::apply(large, transform);
    QVERIFY(!result.isNull());
    const qint64 pixels = static_cast<qint64>(result.width()) * result.height();
    QVERIFY2(pixels <= ImageEditor::kMaxOutputPixels, qPrintable(QString::number(pixels)));
    const qreal ratio = qreal(result.width()) / result.height();
    QVERIFY2(qAbs(ratio - 6000.0 / 4000.0) < 0.01, qPrintable(QString::number(ratio)));
  }

  void orientationIsAppliedAndBakedIntoACopy() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QImage source(40, 20, QImage::Format_RGB32);
    source.fill(Qt::red);
    for (int y = 0; y < source.height(); ++y) {
      for (int x = source.width() / 2; x < source.width(); ++x) {
        source.setPixelColor(x, y, Qt::blue);
      }
    }
    QByteArray jpeg;
    {
      QBuffer buffer(&jpeg);
      QVERIFY(buffer.open(QIODevice::WriteOnly));
      QVERIFY(source.save(&buffer, "JPG"));
    }
    const QString path = dir.filePath(QStringLiteral("oriented.jpg"));
    {
      QFile file(path);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write(withExifOrientation(jpeg, 6)); // rotate 90 clockwise
    }

    // The reader reports the tag and hands back the upright image: 40x20
    // becomes 20x40.
    QImageReader reader(path);
    reader.setAutoTransform(true);
    QVERIFY((reader.transformation() & QImageIOHandler::TransformationRotate90) != 0);
    const QImage oriented = reader.read();
    QCOMPARE(oriented.size(), QSize(20, 40));

    // The editor's size helper agrees with the reader.
    ImageEditor editor;
    QCOMPARE(editor.orientedSize(path), QSize(20, 40));

    // A saved copy bakes the orientation in: the tag is gone and the pixels
    // stay upright.
    QSignalSpy saved(&editor, &ImageEditor::saved);
    editor.saveCopy(path, 0, false, false, 0, 0, 0, 1, 1, 0, 0);
    QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 15000);
    const QString output = saved.first().first().toString();
    QImageReader copyReader(output);
    QCOMPARE(copyReader.transformation(), QImageIOHandler::Transformations(
                                              QImageIOHandler::TransformationNone));
    const QImage copy = copyReader.read();
    QCOMPARE(copy.size(), QSize(20, 40));
    // A clockwise turn sends the source's left half to the top half. JPEG is
    // lossy, so check the dominant channel rather than exact colours.
    const QColor top = copy.pixelColor(copy.width() / 2, 2);
    QVERIFY2(top.red() > 200 && top.blue() < 80, qPrintable(top.name()));
    const QColor bottom = copy.pixelColor(copy.width() / 2, copy.height() - 3);
    QVERIFY2(bottom.blue() > 200 && bottom.red() < 80, qPrintable(bottom.name()));
  }

  void jpegRotationIsLosslessWhenPossible() {
    if (!JpegTransform::available()) {
      QSKIP("jpegtran is not installed");
    }
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("lossless.jpg"));
    // Dimensions that are a whole number of blocks, so -perfect can rotate.
    QImage image(240, 160, QImage::Format_RGB32);
    for (int y = 0; y < image.height(); ++y) {
      for (int x = 0; x < image.width(); ++x) {
        image.setPixelColor(x, y, QColor(x % 256, y % 256, (x + y) % 256));
      }
    }
    image.setColorSpace(QColorSpace::DisplayP3);
    QVERIFY(image.save(source, "JPG", 95));
    const QImage decoded(source);
    QVERIFY(!decoded.isNull());

    ImageEditor editor;
    QSignalSpy saved(&editor, &ImageEditor::saved);
    editor.saveCopy(source, 1, false, false, 0, 0, 0, 1, 1, 0, 0);
    QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 15000);
    const QString turned = saved.first().first().toString();
    const QImage turnedImage(turned);
    QCOMPARE(turnedImage.size(), QSize(160, 240));

    // The turn is the expected one (rounding of a rotated IDCT can differ by a
    // hair, so allow a small tolerance here).
    const QImage expected = decoded.transformed(QTransform().rotate(90), Qt::FastTransformation);
    int maxDifference = 0;
    for (int y = 0; y < turnedImage.height(); ++y) {
      for (int x = 0; x < turnedImage.width(); ++x) {
        const QColor a = turnedImage.pixelColor(x, y);
        const QColor b = expected.pixelColor(x, y);
        maxDifference = qMax(maxDifference,
                             qMax(qMax(qAbs(a.red() - b.red()), qAbs(a.green() - b.green())),
                                  qAbs(a.blue() - b.blue())));
      }
    }
    QVERIFY2(maxDifference <= 6, qPrintable(QString::number(maxDifference)));

    // Losslessness: the inverse turn returns the original pixels exactly. A
    // recompressing path would lose a little on each pass.
    QSignalSpy back(&editor, &ImageEditor::batchFinished);
    editor.saveCopies({turned}, 3, false, false, 0, 0, 42);
    QTRY_COMPARE_WITH_TIMEOUT(back.size(), 1, 15000);
    QCOMPARE(back.first().at(0).toInt(), 1);
    QCOMPARE(back.first().at(3).toInt(), 42);
    const QVariantMap result = back.first().at(2).toList().first().toMap();
    const QImage restored(result.value(QStringLiteral("output")).toString());
    QCOMPARE(restored, decoded);
    QCOMPARE(restored.colorSpace(), decoded.colorSpace());
  }

  void jpegLosslessIsSkippedWhenItCannotApply() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // A PNG is not a JPEG, so the recompressing path runs and still rotates.
    const QString png = dir.filePath(QStringLiteral("plain.png"));
    QVERIFY(QImage(48, 24, QImage::Format_RGB32).save(png, "PNG"));
    ImageEditor editor;
    QSignalSpy saved(&editor, &ImageEditor::saved);
    editor.saveCopy(png, 1, false, false, 0, 0, 0, 1, 1, 0, 0);
    QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 15000);
    QCOMPARE(QImage(saved.first().first().toString()).size(), QSize(24, 48));

    // An EXIF-oriented JPEG must not go lossless: the orientation has to be
    // baked in, which needs the decode path.
    const QString jpeg = dir.filePath(QStringLiteral("oriented.jpg"));
    QImage oriented(40, 20, QImage::Format_RGB32);
    oriented.fill(Qt::red);
    QByteArray bytes;
    {
      QBuffer buffer(&bytes);
      QVERIFY(buffer.open(QIODevice::WriteOnly));
      QVERIFY(oriented.save(&buffer, "JPG"));
    }
    {
      QFile file(jpeg);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write(withExifOrientation(bytes, 6));
    }
    QSignalSpy rotated(&editor, &ImageEditor::saved);
    editor.saveCopy(jpeg, 1, false, false, 0, 0, 0, 1, 1, 0, 0);
    QTRY_COMPARE_WITH_TIMEOUT(rotated.size(), 1, 15000);
    const QImage result(rotated.first().first().toString());
    // The 40x20 source is oriented to 20x40, then turned once: 40x20.
    QCOMPARE(result.size(), QSize(40, 20));
  }

  void colourProfileSurvivesAJPEGCorrection() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("profile.jpg"));
    QImage image(32, 24, QImage::Format_RGB32);
    image.fill(QColor(30, 40, 50));
    const QColorSpace space(QColorSpace::DisplayP3);
    image.setColorSpace(space);
    QVERIFY(image.save(source, "JPG", 95));

    ImageEditor editor;
    QSignalSpy saved(&editor, &ImageEditor::saved);
    editor.saveCopy(source, 0, false, false, 0, 0, 0, 1, 1, 0, 0);
    QTRY_COMPARE_WITH_TIMEOUT(saved.size(), 1, 15000);
    const QImage result(saved.first().first().toString());
    QVERIFY(!result.isNull());
    QVERIFY2(result.colorSpace().isValid(), "the copy lost its colour profile");
    // Not just valid: the same profile, so a swap to sRGB would fail too.
    QCOMPARE(result.colorSpace(), space);
  }

  void correctionsApplyToASelectionAsCopies() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString first = dir.filePath(QStringLiteral("a.png"));
    const QString second = dir.filePath(QStringLiteral("b.png"));
    QVERIFY(QImage(80, 40, QImage::Format_RGB32).save(first, "PNG"));
    QVERIFY(QImage(60, 30, QImage::Format_RGB32).save(second, "PNG"));

    ImageEditor editor;
    QSignalSpy finished(&editor, &ImageEditor::batchFinished);
    QSignalSpy progress(&editor, &ImageEditor::batchProgress);
    editor.saveCopies({first, second}, 1, false, false, 0, 0);
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 20000);
    QCOMPARE(finished.first().at(0).toInt(), 2);
    QCOMPARE(finished.first().at(1).toInt(), 0);
    QVERIFY(progress.size() >= 2);
    QCOMPARE(QImage(dir.filePath(QStringLiteral("a-edited.png"))).size(), QSize(40, 80));
    QCOMPARE(QImage(dir.filePath(QStringLiteral("b-edited.png"))).size(), QSize(30, 60));

    // A missing file counts as a failure and does not stop the run.
    editor.saveCopies({first, dir.filePath(QStringLiteral("missing.png"))}, 0, false, false, 0, 0);
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 2, 20000);
    QCOMPARE(finished.last().at(0).toInt(), 1);
    QCOMPARE(finished.last().at(1).toInt(), 1);
    const QVariantList results = finished.last().at(2).toList();
    QCOMPARE(results.size(), 2);
    QVERIFY(!results.first().toMap().value(QStringLiteral("output")).toString().isEmpty());
    QCOMPARE(results.last().toMap().value(QStringLiteral("source")).toString(),
             dir.filePath(QStringLiteral("missing.png")));
    QVERIFY(!results.last().toMap().value(QStringLiteral("error")).toString().isEmpty());
    // The existing copy was not overwritten; the new one is numbered.
    QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("a-edited-2.png"))));
  }

  void straightenFillsTheFrameWithoutEmptyCorners() {
    QImage source(80, 40, QImage::Format_RGB32);
    source.fill(Qt::darkGreen);

    ImageEditor::Transform turned;
    turned.straightenDegrees = 10.0;
    const QImage result = ImageEditor::apply(source, turned);
    // The frame keeps its size and the crop rectangle still means the same.
    QCOMPARE(result.size(), source.size());
    // Filled, not letterboxed: the corner comes from inside the picture, so it
    // is still the source colour rather than black.
    const QColor corner = result.pixelColor(1, 1);
    QVERIFY2(corner.green() > 80, qPrintable(corner.name()));

    // Zero degrees is the identity.
    QCOMPARE(ImageEditor::apply(source, ImageEditor::Transform{}), source);

    // A straighten before the crop keeps the crop's proportions.
    ImageEditor::Transform cropped;
    cropped.straightenDegrees = 5.0;
    cropped.cropW = 0.5;
    cropped.cropH = 0.5;
    QCOMPARE(ImageEditor::apply(source, cropped).size(), QSize(40, 20));
  }

  void correctionsCopyARegionToTheClipboard() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("region.png"));
    QVERIFY(QImage(64, 48, QImage::Format_RGB32).save(source, "PNG"));

    const QString offered = dir.filePath(QStringLiteral("offered.png"));
    QFile helper(dir.filePath(QStringLiteral("wl-copy")));
    QVERIFY(helper.open(QIODevice::WriteOnly));
    helper.write("#!/bin/sh\nexec /bin/cat > '");
    helper.write(offered.toUtf8());
    helper.write("'\n");
    helper.close();
    QVERIFY(helper.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    const QByteArray oldPath = qgetenv("PATH");
    const auto restore = qScopeGuard([&] { qputenv("PATH", oldPath); });
    qputenv("PATH", dir.path().toUtf8() + ':' + oldPath);

    ImageEditor editor;
    QSignalSpy copied(&editor, &ImageEditor::copied);
    QSignalSpy failed(&editor, &ImageEditor::failed);
    // A quarter of the image: it has to come back without error.
    editor.copyRegion(source, 0, false, false, 0, 0.5, 0.5, 0.5, 0.5);
    QTRY_COMPARE_WITH_TIMEOUT(copied.size(), 1, 15000);
    QCOMPARE(failed.size(), 0);
    QCOMPARE(QImage(offered).size(), QSize(32, 24));

    editor.copyRegion(dir.filePath(QStringLiteral("missing.png")), 0, false, false, 0, 0, 0, 1, 1);
    QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 1, 5000);
    QVERIFY(!failed.first().first().toString().isEmpty());
  }

  void printActionCoversPicturesAndDocuments() {
    ActionLauncher launcher;
    ActionRegistry registry(&launcher);
    QVERIFY(registry.appliesToKind(QStringLiteral("print"), false, false));
    QVERIFY(registry.appliesToKind(QStringLiteral("print"), false, true));
    QVERIFY(!registry.appliesToKind(QStringLiteral("print"), true, false));
  }

  void correctionsActionIsNativeAndForStills() {
    ActionLauncher launcher;
    ActionRegistry registry(&launcher);
    QVERIFY(registry.isNative(QStringLiteral("corrections")));
    QVERIFY(registry.appliesTo(QStringLiteral("corrections"), false));
    QVERIFY(!registry.appliesTo(QStringLiteral("corrections"), true));
    QVERIFY(registry.isNative(QStringLiteral("compare")));
    QVERIFY(registry.appliesTo(QStringLiteral("compare"), false));
    QVERIFY(!registry.appliesTo(QStringLiteral("compare"), true));
  }

  // Keywords, ratings and captions read from files form a layer under the
  // local organization: merged into every reader, never stored as local
  // values, and hidden or cleared only by rows kept in Omaroll's settings.
  void keywordsFromFilesMergeWithLocalTags() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    const QString kestrel = embeddedFixture(dir, QStringLiteral("kestrel.png"));
    const QString temple = embeddedFixture(dir, QStringLiteral("temple.png"));

    AppSettings settings;
    QVERIFY(settings.createTag(QStringLiteral("Animals")));
    QSignalSpy tags(&settings, &AppSettings::tagsChanged);
    QSignalSpy marks(&settings, &AppSettings::marksChanged);
    settings.setEmbedded({embeddedUpdate(kestrel, {QStringLiteral("animals/Birds/kestrel"), QStringLiteral("wildlife")}, 4,
                                         QStringLiteral("On a post")),
                          embeddedUpdate(temple, {QStringLiteral("Places/Japan")})});
    // One signal of each kind for the whole batch.
    QCOMPARE(tags.size(), 1);
    QCOMPARE(marks.size(), 1);
    // Names merge ignoring case and the local spelling wins, level by level;
    // the levels above a keyword exist, so the tree has no gaps.
    const QStringList names = settings.tagNames();
    for (const char* name : {"Animals", "Animals/Birds", "Animals/Birds/kestrel", "wildlife", "Places", "Places/Japan"})
      QVERIFY2(names.contains(QString::fromLatin1(name)), name);
    QVERIFY(!names.contains(QStringLiteral("animals")));
    QCOMPARE(settings.tagsForPath(kestrel), QStringList({QStringLiteral("Animals/Birds/kestrel"), QStringLiteral("wildlife")}));
    QCOMPARE(settings.tagPaths(QStringLiteral("Animals")), QStringList{kestrel});
    QCOMPARE(settings.tagPaths(QStringLiteral("places")), QStringList{temple});
    QCOMPARE(settings.tagItemCount(QStringLiteral("Places")), 1);
    QCOMPARE(settings.tagsByPath().value(kestrel), settings.tagsForPath(kestrel));
    QCOMPARE(settings.rating(kestrel), 4);
    QCOMPARE(settings.caption(kestrel), QStringLiteral("On a post"));
    QCOMPARE(settings.ratedCount(), 1);
    // Nothing from the file is stored as a local value or counted by the
    // launch check.
    QCOMPARE(AppSettings::organizationSize(settings.organizationState()), 1);
    QVERIFY(QSettings(settingsFile(), QSettings::IniFormat).value(QStringLiteral("library/ratings")).toStringList().isEmpty());

    // A local value wins; clearing the file's value is kept here.
    settings.setRating({kestrel}, 2);
    QCOMPARE(settings.rating(kestrel), 2);
    settings.setRating({kestrel}, 0);
    QCOMPARE(settings.rating(kestrel), 0);
    QCOMPARE(settings.ratedCount(), 0);
    settings.setCaption(kestrel, QString());
    QVERIFY(settings.caption(kestrel).isEmpty());
    // Undo takes the cleared caption back exactly.
    QVERIFY(settings.canUndo());
    settings.undo();
    QCOMPARE(settings.caption(kestrel), QStringLiteral("On a post"));
    settings.setCaption(kestrel, QString());

    {
      AppSettings restarted;
      restarted.setEmbedded({embeddedUpdate(kestrel, {QStringLiteral("wildlife")}, 4, QStringLiteral("On a post"))});
      QCOMPARE(restarted.rating(kestrel), 0);
      QVERIFY(restarted.caption(kestrel).isEmpty());
      QCOMPARE(AppSettings::organizationSize(restarted.organizationState()), 3);
      // A new local value drops the cleared row.
      restarted.setRating({kestrel}, 3);
      QCOMPARE(restarted.rating(kestrel), 3);
      restarted.setRating({kestrel}, 0);
      QCOMPARE(restarted.rating(kestrel), 0);
      restarted.setCaption(kestrel, QStringLiteral("Mine"));
      QCOMPARE(restarted.caption(kestrel), QStringLiteral("Mine"));
      QCOMPARE(AppSettings::organizationSize(restarted.organizationState()), 3);
    }

    // The switch empties the layer and keeps what was hidden or cleared.
    settings.setReadEmbeddedMetadata(false);
    QVERIFY(!settings.tagNames().contains(QStringLiteral("wildlife")));
    QCOMPARE(settings.tagsForPath(temple), QStringList());
    settings.setEmbedded({embeddedUpdate(temple, {QStringLiteral("Places/Japan")})});
    QCOMPARE(settings.tagsForPath(temple), QStringList());
    QVERIFY(!AppSettings().readEmbeddedMetadata());
    settings.setReadEmbeddedMetadata(true);
    settings.setEmbedded({embeddedUpdate(temple, {QStringLiteral("Places/Japan")})});
    QCOMPARE(settings.tagsForPath(temple), QStringList{QStringLiteral("Places/Japan")});

    // A file that leaves the library takes its keywords with it.
    settings.retainEmbedded({kestrel});
    QVERIFY(!settings.tagNames().contains(QStringLiteral("Places")));

    // A file the viewer read outside the library counts only for itself.
    const QString outside = embeddedFixture(dir, QStringLiteral("outside.png"));
    settings.noteEmbeddedRead(outside, {QStringLiteral("Loose")}, 5, QStringLiteral("Viewer only"));
    QCOMPARE(settings.tagsForPath(outside), QStringList{QStringLiteral("Loose")});
    QCOMPARE(settings.rating(outside), 5);
    QVERIFY(!settings.tagNames().contains(QStringLiteral("Loose")));
    QVERIFY(!settings.tagsByPath().contains(outside));
    QCOMPARE(settings.ratedCount(), 0);
  }

  void removingAKeywordFromAFileIsKeptHere() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    const QString bird = embeddedFixture(dir, QStringLiteral("bird.png"));
    const QString trip = embeddedFixture(dir, QStringLiteral("trip.png"));
    const auto load = [&](AppSettings& settings) {
      settings.setEmbedded({embeddedUpdate(bird, {QStringLiteral("wildlife"), QStringLiteral("kestrel")}),
                            embeddedUpdate(trip, {QStringLiteral("Places/Japan"), QStringLiteral("Places")})});
    };
    const QByteArray before = fileHash(bird);
    {
      AppSettings settings;
      load(settings);
      // "Remove tag" while filtering: the file keeps its keyword, hidden here.
      settings.removeTag(QStringLiteral("Wildlife"), {bird});
      QCOMPARE(settings.tagsForPath(bird), QStringList{QStringLiteral("kestrel")});
      QVERIFY(!settings.tagNames().contains(QStringLiteral("wildlife")));
      QVERIFY(settings.tagPaths(QStringLiteral("wildlife")).isEmpty());
      // Removing a parent hides everything nested under it on that file.
      settings.removeTag(QStringLiteral("Places"), {trip});
      QVERIFY(settings.tagsForPath(trip).isEmpty());
      QVERIFY(!settings.tagNames().contains(QStringLiteral("Places/Japan")));
      QCOMPARE(AppSettings::organizationSize(settings.organizationState()), 2);
    }
    QCOMPARE(fileHash(bird), before);
    {
      // Still hidden after a restart.
      AppSettings settings;
      load(settings);
      QCOMPARE(settings.tagsForPath(bird), QStringList{QStringLiteral("kestrel")});
      // Adding it again shows it, as a local tag too, and drops the row.
      // Hidden everywhere, it is no tag until created again.
      QVERIFY(!settings.tagNames().contains(QStringLiteral("wildlife")));
      QVERIFY(settings.createTag(QStringLiteral("wildlife")));
      QVERIFY(settings.addTag(QStringLiteral("wildlife"), {bird}));
      QCOMPARE(AppSettings::organizationSize(settings.organizationState()), 3);
      QVERIFY(settings.tagsForPath(bird).contains(QStringLiteral("wildlife")));
      // A tag that exists only in files gets its local key on adding.
      QVERIFY(settings.addTag(QStringLiteral("kestrel"), {trip}));
      QVERIFY(settings.tagPaths(QStringLiteral("kestrel")).contains(trip));
      QVERIFY(settings.createTag(QStringLiteral("Places/Japan")));
      QVERIFY(settings.addTag(QStringLiteral("Places/Japan"), {trip}));
      QCOMPARE(settings.tagsForPath(trip), QStringList({QStringLiteral("Places/Japan"), QStringLiteral("kestrel")}));
    }
    {
      AppSettings settings;
      load(settings);
      QVERIFY(settings.tagsForPath(bird).contains(QStringLiteral("wildlife")));
    }
  }

  void renamingAndDeletingKeywordsFromFiles() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    const QString first = embeddedFixture(dir, QStringLiteral("first.png"));
    const QString second = embeddedFixture(dir, QStringLiteral("second.png"));
    AppSettings settings;
    settings.setEmbedded({embeddedUpdate(first, {QStringLiteral("Travel"), QStringLiteral("Travel/Japan")}),
                          embeddedUpdate(second, {QStringLiteral("Travel/Japan/Tokyo"), QStringLiteral("Food")})});
    QVariantMap view{{QStringLiteral("tag"), QStringLiteral("Travel/Japan")}};
    QVERIFY(settings.saveSmartCollection(QStringLiteral("Japan"), view));

    // A rename moves the keyword and everything under it: removal rows for
    // the old name, local tags under the new one.
    QVERIFY(settings.renameTag(QStringLiteral("Travel"), QStringLiteral("Trips")));
    const QStringList names = settings.tagNames();
    QVERIFY(names.contains(QStringLiteral("Trips/Japan/Tokyo")));
    QVERIFY(!names.contains(QStringLiteral("Travel")));
    QVERIFY(!names.contains(QStringLiteral("Travel/Japan")));
    QCOMPARE(settings.tagsForPath(second), QStringList({QStringLiteral("Trips/Japan/Tokyo"), QStringLiteral("Food")}));
    QCOMPARE(settings.tagPaths(QStringLiteral("Trips")), QStringList({first, second}));
    QCOMPARE(settings.smartCollection(QStringLiteral("Japan")).value(QStringLiteral("tag")).toString(),
             QStringLiteral("Trips/Japan"));
    // A name that a keyword elsewhere still holds is a clash.
    QVERIFY(!settings.renameTag(QStringLiteral("Trips"), QStringLiteral("food")));

    // Deleting a keyword only in files hides it on every file that has it,
    // and takes its saved views.
    QVERIFY(settings.saveSmartCollection(QStringLiteral("Meals"), {{QStringLiteral("tag"), QStringLiteral("Food")}}));
    QCOMPARE(settings.deleteTag(QStringLiteral("Food")), 1);
    QVERIFY(!settings.tagNames().contains(QStringLiteral("Food")));
    QCOMPARE(settings.tagsForPath(second), QStringList{QStringLiteral("Trips/Japan/Tokyo")});
    settings.deleteTag(QStringLiteral("Trips"));
    QVERIFY(settings.tagsForPath(first).isEmpty());
    QVERIFY(settings.tagsForPath(second).isEmpty());
    QCOMPARE(settings.deleteTag(QStringLiteral("Trips")), 0);

    // A keyword already hidden on a file stays hidden through a rename: the
    // file gets no local tag under the new name.
    const QString hid = embeddedFixture(dir, QStringLiteral("hid.png"));
    const QString kept = embeddedFixture(dir, QStringLiteral("kept.png"));
    const QString hidParent = embeddedFixture(dir, QStringLiteral("hid-parent.png"));
    const QString keptNested = embeddedFixture(dir, QStringLiteral("kept-nested.png"));
    settings.setEmbedded({embeddedUpdate(hid, {QStringLiteral("Holiday"), QStringLiteral("Holiday/Rome")}),
                          embeddedUpdate(kept, {QStringLiteral("Holiday")}),
                          embeddedUpdate(hidParent, {QStringLiteral("Places/Japan")}),
                          embeddedUpdate(keptNested, {QStringLiteral("Places/Japan")})});
    settings.removeTag(QStringLiteral("Holiday"), {hid});
    QVERIFY(settings.tagsForPath(hid).isEmpty());
    QVERIFY(settings.renameTag(QStringLiteral("Holiday"), QStringLiteral("Vacation")));
    QVERIFY(settings.tagsForPath(hid).isEmpty());
    QCOMPARE(settings.tagsForPath(kept), QStringList{QStringLiteral("Vacation")});
    QCOMPARE(settings.tagPaths(QStringLiteral("Vacation")), QStringList{kept});
    // Nested: a hidden parent hides the child, so renaming the child skips it.
    settings.removeTag(QStringLiteral("Places"), {hidParent});
    QVERIFY(settings.renameTag(QStringLiteral("Places/Japan"), QStringLiteral("Asia/Japan")));
    QVERIFY(settings.tagsForPath(hidParent).isEmpty());
    QCOMPARE(settings.tagsForPath(keptNested), QStringList{QStringLiteral("Asia/Japan")});
    QCOMPARE(settings.tagPaths(QStringLiteral("Asia/Japan")), QStringList{keptNested});
    // The old name is hidden wherever it was, so deleting it changes nothing.
    const int rows = AppSettings::organizationSize(settings.organizationState());
    QCOMPARE(settings.deleteTag(QStringLiteral("Holiday")), 0);
    QCOMPARE(AppSettings::organizationSize(settings.organizationState()), rows);
  }

  void renamingATagUnderAParentKeepsTheParentsSpelling() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    const QString file = embeddedFixture(dir, QStringLiteral("cat.png"));
    {
      AppSettings settings;
      QVERIFY(settings.createTag(QStringLiteral("animals")));
      QVERIFY(settings.createTag(QStringLiteral("cat")));
      QVERIFY(settings.addTag(QStringLiteral("cat"), {file}));
      // The parent is typed in another case than the tag that exists.
      QVERIFY(settings.renameTag(QStringLiteral("cat"), QStringLiteral("Animals/cat")));
      const QStringList names = settings.tagNames();
      QVERIFY(names.contains(QStringLiteral("animals")));
      QVERIFY(names.contains(QStringLiteral("animals/cat")));
      QVERIFY(!names.contains(QStringLiteral("Animals")));
      QVERIFY(!names.contains(QStringLiteral("Animals/cat")));
      QVERIFY(!names.contains(QStringLiteral("cat")));
      QSet<QString> folded;
      for (const QString& name : names) {
        QVERIFY2(!folded.contains(name.toLower()), qPrintable(name));
        folded.insert(name.toLower());
      }
      QCOMPARE(settings.tagPaths(QStringLiteral("animals/cat")), QStringList{file});
      QCOMPARE(settings.existingTag(QStringLiteral("Animals/cat")), QStringLiteral("animals/cat"));

      // Deeper: an existing parent keeps its spelling, a new one is as typed.
      QVERIFY(settings.renameTag(QStringLiteral("animals/cat"), QStringLiteral("ANIMALS/Pets/cat")));
      QVERIFY(settings.tagNames().contains(QStringLiteral("animals/Pets")));
      QCOMPARE(settings.tagPaths(QStringLiteral("animals/Pets/cat")), QStringList{file});
      QVERIFY(!settings.tagNames().contains(QStringLiteral("ANIMALS")));
      // Respelling only the parent through its child changes nothing.
      QVERIFY(!settings.renameTag(QStringLiteral("animals/Pets/cat"), QStringLiteral("Animals/pets/cat")));
      // The last name can still change case.
      QVERIFY(settings.renameTag(QStringLiteral("animals/Pets/cat"), QStringLiteral("Animals/pets/Cat")));
      QCOMPARE(settings.tagPaths(QStringLiteral("animals/Pets/Cat")), QStringList{file});
    }
    AppSettings reloaded;
    QVERIFY(reloaded.tagNames().contains(QStringLiteral("animals")));
    QVERIFY(!reloaded.tagNames().contains(QStringLiteral("Animals")));
    QVERIFY(!reloaded.tagNames().contains(QStringLiteral("ANIMALS")));
    QCOMPARE(reloaded.tagPaths(QStringLiteral("animals/Pets/Cat")), QStringList{file});
  }

  void renamingATagUnderAParentOnlyFilesCarryKeepsItsSpelling() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    const QString dog = embeddedFixture(dir, QStringLiteral("dog.png"));
    const QString flower = embeddedFixture(dir, QStringLiteral("flower.png"));
    AppSettings settings;
    settings.setEmbedded({embeddedUpdate(dog, {QStringLiteral("Animals/Dog")})});
    QVERIFY(settings.createTag(QStringLiteral("Flower")));
    QVERIFY(settings.addTag(QStringLiteral("Flower"), {flower}));
    QVERIFY(settings.renameTag(QStringLiteral("Flower"), QStringLiteral("animals/Cat")));
    const QStringList names = settings.tagNames();
    QVERIFY2(names.contains(QStringLiteral("Animals/Cat")), qPrintable(names.join(u',')));
    QVERIFY2(names.contains(QStringLiteral("Animals/Dog")), qPrintable(names.join(u',')));
    QVERIFY2(!names.contains(QStringLiteral("animals")), qPrintable(names.join(u',')));
    QCOMPARE(settings.tagPaths(QStringLiteral("Animals/Cat")), QStringList{flower});
    QCOMPARE(settings.tagsForPath(dog), QStringList{QStringLiteral("Animals/Dog")});
  }

  void hidingAKeywordAcrossManyFilesReadsNoFiles() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    AppSettings settings;
    QList<AppSettings::EmbeddedUpdate> batch;
    constexpr int kFiles = 10'000;
    for (int index = 0; index < kFiles; ++index) {
      AppSettings::EmbeddedUpdate update;
      update.path = dir.filePath(QStringLiteral("missing %1.jpg").arg(index));
      update.values.keywords = {QStringLiteral("Holiday"), QStringLiteral("Beach/Sand")};
      update.values.bytes = 1000 + index;
      update.values.modified = 1'700'000'000'000 + index;
      update.values.device = 1;
      update.values.inode = 10'000 + index;
      batch.append(update);
    }
    settings.setEmbedded(batch);
    QCOMPARE(settings.tagItemCount(QStringLiteral("Beach")), kFiles);
    // Rows take the identity the index read the files with; nothing is read
    // here, and the fingerprints follow from a worker.
    QStringList reads;
    AppSettings::s_fingerprintReadPaths = &reads;
    QElapsedTimer timer;
    timer.start();
    settings.deleteTag(QStringLiteral("Holiday"));
    const qint64 deleted = timer.elapsed();
    settings.renameTag(QStringLiteral("Beach"), QStringLiteral("Coast"));
    const qint64 elapsed = timer.elapsed();
    AppSettings::s_fingerprintReadPaths = nullptr;
    qInfo() << "PERF delete a keyword on" << kFiles << "files ms" << deleted << "then rename ms" << elapsed - deleted;
    QVERIFY(reads.isEmpty());
    // A quadratic walk takes far longer than either budget; the Debug ASan
    // build runs this about fifteen times slower than Release.
#if defined(__SANITIZE_ADDRESS__)
    constexpr qint64 kBudgetMs = 15000;
#else
    constexpr qint64 kBudgetMs = 3000;
#endif
    QVERIFY2(elapsed < kBudgetMs, qPrintable(QString::number(elapsed)));
    QVERIFY(!settings.tagNames().contains(QStringLiteral("Holiday")));
    QCOMPARE(settings.tagItemCount(QStringLiteral("Coast/Sand")), kFiles);
    QCOMPARE(AppSettings::organizationSize(settings.organizationState()), 2 * kFiles + kFiles + 2);
  }

  void aFileReplacedAtItsPathCanBeHiddenAgain() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    QVERIFY(QDir().mkpath(dir.filePath(QStringLiteral("library"))));
    const QString file = embeddedFixture(dir, QStringLiteral("library/shot.png"));
    AppSettings settings;
    settings.setEmbedded({embeddedUpdate(file, {QStringLiteral("Noise")}, 4)});
    settings.removeTag(QStringLiteral("Noise"), {file});
    settings.setRating({file}, 0);
    settings.waitForFingerprints();
    // The file went away, and a scan saw that. Another file at that path
    // afterwards, with other bytes: the rows can't be sure it is theirs, so
    // its keyword and rating show. (A file replaced between two scans is an
    // editor's save, and keeps them: hiddenKeywordsStayHiddenThroughAnAtomicSave.)
    const auto scan = [&] {
      return CaptureScanner::scan({{dir.filePath(QStringLiteral("library")), 1, CaptureRecord::Picture,
                                    CaptureRecord::Video}});
    };
    const QString replacement = dir.filePath(QStringLiteral("replacement.png"));
    writeSmallFile(replacement, QByteArray(300, 'z'));
    QVERIFY(QFile::remove(file));
    settings.reconcileTags(scan());
    QVERIFY(QFile::rename(replacement, file));
    settings.reconcileTags(scan());
    settings.setEmbedded({embeddedUpdate(file, {QStringLiteral("Noise")}, 4)});
    QCOMPARE(settings.tagsForPath(file), QStringList{QStringLiteral("Noise")});
    QCOMPARE(settings.rating(file), 4);
    // Hiding them again works, for the file there now.
    settings.removeTag(QStringLiteral("Noise"), {file});
    QVERIFY(settings.tagsForPath(file).isEmpty());
    settings.setRating({file}, 0);
    QCOMPARE(settings.rating(file), 0);
  }

  void hiddenKeywordsStayHiddenThroughAnAtomicSave() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    QVERIFY(QDir().mkpath(dir.filePath(QStringLiteral("library"))));
    const QString file = embeddedFixture(dir, QStringLiteral("library/shot.png"));
    const auto scan = [&] {
      return CaptureScanner::scan({{dir.filePath(QStringLiteral("library")), 1, CaptureRecord::Picture,
                                    CaptureRecord::Video}});
    };
    AppSettings settings;
    settings.setEmbedded({embeddedUpdate(file, {QStringLiteral("Noise")}, 4)});
    settings.removeTag(QStringLiteral("Noise"), {file});
    settings.setRating({file}, 0);
    settings.waitForFingerprints();
    settings.reconcileTags(scan());
    // An editor saves the picture by renaming a new file over it. It is the
    // same picture to the user, so what was hidden on it stays hidden.
    const QString staged = dir.filePath(QStringLiteral("library/.staged-save"));
    writeSmallFile(staged, QByteArray(300, 'z'));
    QCOMPARE(::rename(QFile::encodeName(staged).constData(), QFile::encodeName(file).constData()), 0);
    settings.reconcileTags(scan());
    settings.setEmbedded({embeddedUpdate(file, {QStringLiteral("Noise")}, 4)});
    QVERIFY(settings.tagsForPath(file).isEmpty());
    QCOMPARE(settings.rating(file), 0);
  }

  void aFileLeavingTheLibraryUpdatesCountsWithLocalMarks() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    const QString file = embeddedFixture(dir, QStringLiteral("shot.png"));
    AppSettings settings;
    // A local caption, and a rating only from the file.
    settings.setCaption(file, QStringLiteral("Mine"));
    settings.setEmbedded({embeddedUpdate(file, {}, 3)});
    QCOMPARE(settings.ratedCount(), 1);
    QSignalSpy marks(&settings, &AppSettings::marksChanged);
    settings.retainEmbedded({});
    QCOMPARE(settings.ratedCount(), 0);
    QCOMPARE(marks.size(), 1);
  }

  void clearedValuesGetFingerprintsThroughUndo() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    const QString shot = embeddedFixture(dir, QStringLiteral("shot.png"));
    AppSettings settings;
    settings.setEmbedded({embeddedUpdate(shot, {}, 4, QStringLiteral("From the camera"))});
    // Clearing a rating alone starts the fingerprint worker.
    settings.setRating({shot}, 0);
    QCOMPARE(settings.pendingFingerprints(), 1);
    // Clearing the caption too, before the worker is back: this undo step's
    // snapshot holds the rating row without its fingerprint.
    settings.setCaption(shot, {});
    QCOMPARE(settings.pendingFingerprints(), 2);
    settings.waitForFingerprints();
    QCOMPARE(settings.pendingFingerprints(), 0);
    QCOMPARE(settings.undo(), QStringLiteral("Undone"));
    QCOMPARE(settings.caption(shot), QStringLiteral("From the camera"));
    QCOMPARE(settings.rating(shot), 0);
    // The restored row takes the fingerprint already read, without a read.
    QCOMPARE(settings.pendingFingerprints(), 0);
    // So does a row written again for the same file.
    settings.setRating({shot}, 3);
    settings.setRating({shot}, 0);
    QCOMPARE(settings.pendingFingerprints(), 0);
    // A changed file gets a new row, read again.
    writeSmallFile(shot, QByteArray(32, 'x'));
    settings.setEmbedded({embeddedUpdate(shot, {}, 4, QStringLiteral("From the camera"))});
    settings.setRating({shot}, 5);
    settings.setRating({shot}, 0);
    QCOMPARE(settings.pendingFingerprints(), 1);
    settings.waitForFingerprints();
    QCOMPARE(settings.pendingFingerprints(), 0);
  }

  void hiddenKeywordsFollowTheirFiles() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    QVERIFY(QDir().mkpath(dir.filePath(QStringLiteral("library/sub"))));
    const QString original = embeddedFixture(dir, QStringLiteral("library/shot.png"));
    AppSettings settings;
    settings.setEmbedded({embeddedUpdate(original, {QStringLiteral("Noise"), QStringLiteral("Keep")}, 5)});
    settings.removeTag(QStringLiteral("Noise"), {original});
    settings.setRating({original}, 0);
    // Rows written from the index's identity get their fingerprint on a worker.
    QVERIFY(settings.pendingFingerprints() > 0);
    settings.waitForFingerprints();
    QCOMPARE(settings.pendingFingerprints(), 0);

    // Renamed in Omaroll: the rows and the values read from the file move.
    const QString renamed = dir.filePath(QStringLiteral("library/renamed.png"));
    QVERIFY(QFile::rename(original, renamed));
    settings.relocatePath(original, renamed);
    QCOMPARE(settings.tagsForPath(renamed), QStringList{QStringLiteral("Keep")});
    settings.setEmbedded({embeddedUpdate(renamed, {QStringLiteral("Noise"), QStringLiteral("Keep")}, 5)});
    QCOMPARE(settings.tagsForPath(renamed), QStringList{QStringLiteral("Keep")});
    QCOMPARE(settings.rating(renamed), 0);
    settings.waitForFingerprints();

    // Moved outside Omaroll: the next scan's reconcile finds it by content.
    const QString moved = dir.filePath(QStringLiteral("library/sub/moved.png"));
    QVERIFY(QFile::rename(renamed, moved));
    const auto records = CaptureScanner::scan({{dir.filePath(QStringLiteral("library")), 2, CaptureRecord::Picture,
                                                CaptureRecord::Video}});
    settings.reconcileTags(records);
    settings.setEmbedded({embeddedUpdate(moved, {QStringLiteral("Noise"), QStringLiteral("Keep")}, 5)});
    settings.retainEmbedded({moved});
    QCOMPARE(settings.tagsForPath(moved), QStringList{QStringLiteral("Keep")});
    QCOMPARE(settings.rating(moved), 0);
    {
      AppSettings restarted;
      restarted.setEmbedded({embeddedUpdate(moved, {QStringLiteral("Noise"), QStringLiteral("Keep")}, 5)});
      QCOMPARE(restarted.tagsForPath(moved), QStringList{QStringLiteral("Keep")});
      QCOMPARE(restarted.rating(moved), 0);
    }
  }

  void removalRowsTravelInBackups() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    const QString file = embeddedFixture(dir, QStringLiteral("photo.png"));
    AppSettings settings;
    QVERIFY(settings.createAlbum(QStringLiteral("Trip")));
    QVERIFY(settings.addToAlbum(QStringLiteral("Trip"), {file}));
    settings.setEmbedded({embeddedUpdate(file, {QStringLiteral("Noise"), QStringLiteral("Keep")}, 5, QStringLiteral("Words"))});
    settings.removeTag(QStringLiteral("Noise"), {file});
    settings.setRating({file}, 0);
    settings.setCaption(file, QString());
    settings.waitForFingerprints();

    // Without its two new members, the file is exactly what the same state
    // with nothing hidden encodes to: 1.18's format.
    const AppSettings::OrganizationState state = settings.organizationState();
    QCOMPARE(state.removedEmbeddedTags.size(), 1);
    QCOMPARE(state.clearedEmbedded.keys(), QStringList({QStringLiteral("caption"), QStringLiteral("rating")}));
    const QByteArray withRows = AppSettings::encodeOrganization(state);
    AppSettings::OrganizationState plain = state;
    plain.removedEmbeddedTags.clear();
    plain.clearedEmbedded.clear();
    QJsonObject stripped = QJsonDocument::fromJson(withRows).object();
    QVERIFY(stripped.contains(QStringLiteral("removedEmbeddedTags")));
    QVERIFY(stripped.contains(QStringLiteral("clearedEmbedded")));
    stripped.remove(QStringLiteral("removedEmbeddedTags"));
    stripped.remove(QStringLiteral("clearedEmbedded"));
    const auto withoutStamp = [](QJsonObject object) {
      object.remove(QStringLiteral("exportedAt"));
      return QJsonDocument(object).toJson(QJsonDocument::Indented);
    };
    QCOMPARE(withoutStamp(stripped), withoutStamp(QJsonDocument::fromJson(AppSettings::encodeOrganization(plain)).object()));
    // The launch check counts each row; the values from the file never.
    QCOMPARE(AppSettings::snapshotSize(withRows), AppSettings::organizationSize(state));
    QCOMPARE(AppSettings::snapshotSize(withRows), AppSettings::snapshotSize(AppSettings::encodeOrganization(plain)) + 3);

    const QString backup = dir.filePath(QStringLiteral("backup.json"));
    QVERIFY(settings.exportOrganization(backup).value(QStringLiteral("ok")).toBool());

    // A 1.18 backup restores with no rows: what was hidden since shows again,
    // and the message says so.
    const QString old = dir.filePath(QStringLiteral("omaroll-1.18.json"));
    QVERIFY(QFile::copy(QFINDTESTDATA("fixtures/organization-1.18.0.json"), old));
    {
      QFile fixture(old);
      QVERIFY(fixture.open(QIODevice::ReadWrite));
      QByteArray bytes = fixture.readAll();
      bytes.replace("/FIXTURE/photo.png", file.toUtf8());
      fixture.resize(0);
      fixture.write(bytes);
    }
    const QVariantMap restored = settings.importOrganization(old);
    QVERIFY2(restored.value(QStringLiteral("ok")).toBool(), qPrintable(restored.value(QStringLiteral("message")).toString()));
    QVERIFY(restored.value(QStringLiteral("message")).toString().contains(QStringLiteral("hidden since this backup show again")));
    QVERIFY(settings.organizationState().removedEmbeddedTags.isEmpty());
    QVERIFY(settings.organizationState().clearedEmbedded.isEmpty());
    QCOMPARE(settings.albumPaths(QStringLiteral("Old album")), QStringList{file});
    QVERIFY(settings.tagsForPath(file).contains(QStringLiteral("Noise")));
    QCOMPARE(settings.rating(file), 5);

    // The branch's own backup brings the rows back.
    QVERIFY(settings.importOrganization(backup).value(QStringLiteral("ok")).toBool());
    QCOMPARE(settings.tagsForPath(file), QStringList{QStringLiteral("Keep")});
    QCOMPARE(settings.rating(file), 0);
    QVERIFY(settings.caption(file).isEmpty());
    {
      AppSettings restarted;
      restarted.setEmbedded({embeddedUpdate(file, {QStringLiteral("Noise"), QStringLiteral("Keep")}, 5, QStringLiteral("Words"))});
      QCOMPARE(restarted.tagsForPath(file), QStringList{QStringLiteral("Keep")});
      QVERIFY(restarted.caption(file).isEmpty());
    }

    // Malformed new members refuse the whole file and change nothing.
    QFile exported(backup);
    QVERIFY(exported.open(QIODevice::ReadOnly));
    const QJsonObject good = QJsonDocument::fromJson(exported.readAll()).object();
    const auto refused = [&](const std::function<void(QJsonObject&)>& damage) {
      QJsonObject bad = good;
      damage(bad);
      const QString path = dir.filePath(QStringLiteral("bad.json"));
      QFile out(path);
      if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
      out.write(QJsonDocument(bad).toJson());
      out.close();
      AppSettings::DecodedOrganization decoded;
      return !settings.importOrganization(path).value(QStringLiteral("ok")).toBool() &&
             !AppSettings::decodeOrganization(QJsonDocument(bad).toJson(), decoded).isEmpty();
    };
    QVERIFY(refused([](QJsonObject& root) { root.insert(QStringLiteral("removedEmbeddedTags"), QJsonArray()); }));
    QVERIFY(refused([](QJsonObject& root) { root.insert(QStringLiteral("clearedEmbedded"), QStringLiteral("x")); }));
    QVERIFY(refused([](QJsonObject& root) {
      QJsonObject cleared = root.value(QStringLiteral("clearedEmbedded")).toObject();
      cleared.insert(QStringLiteral("stars"), cleared.value(QStringLiteral("rating")));
      root.insert(QStringLiteral("clearedEmbedded"), cleared);
    }));
    QVERIFY(refused([](QJsonObject& root) {
      QJsonObject removed = root.value(QStringLiteral("removedEmbeddedTags")).toObject();
      QJsonArray rows = removed.value(QStringLiteral("Noise")).toArray();
      QJsonObject row = rows.first().toObject();
      row.insert(QStringLiteral("fingerprint"), QStringLiteral("not base64!"));
      rows[0] = row;
      removed.insert(QStringLiteral("Noise"), rows);
      root.insert(QStringLiteral("removedEmbeddedTags"), removed);
    }));
    QVERIFY(refused([](QJsonObject& root) {
      QJsonObject removed = root.value(QStringLiteral("removedEmbeddedTags")).toObject();
      removed.insert(QStringLiteral("Other"), QJsonArray{QJsonObject{{QStringLiteral("path"), QString()}}});
      root.insert(QStringLiteral("removedEmbeddedTags"), removed);
    }));
    QCOMPARE(settings.tagsForPath(file), QStringList{QStringLiteral("Keep")});
    QCOMPARE(settings.rating(file), 0);
    // A name that normalizes to nothing is dropped after its rows check out,
    // as tags are.
    QJsonObject blank = good;
    QJsonObject removed = blank.value(QStringLiteral("removedEmbeddedTags")).toObject();
    removed.insert(QStringLiteral(" / "), removed.value(QStringLiteral("Noise")));
    blank.insert(QStringLiteral("removedEmbeddedTags"), removed);
    AppSettings::DecodedOrganization decoded;
    QVERIFY(AppSettings::decodeOrganization(QJsonDocument(blank).toJson(), decoded).isEmpty());
    QCOMPARE(decoded.removedEmbeddedTags.keys(), QStringList{QStringLiteral("Noise")});
  }

  // What the chips under a file and the Organize checks read.
  void organizationForCountsAllSomeAndNone() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    const QString a = embeddedFixture(dir, QStringLiteral("a.png"));
    const QString b = embeddedFixture(dir, QStringLiteral("b.png"));
    const QString c = embeddedFixture(dir, QStringLiteral("c.png"));
    AppSettings settings;
    QVERIFY(settings.createAlbum(QStringLiteral("Trip")));
    QVERIFY(settings.createAlbum(QStringLiteral("Empty")));
    QVERIFY(settings.addToAlbum(QStringLiteral("Trip"), {a, b}));
    QVERIFY(settings.createTag(QStringLiteral("Travel")));
    QVERIFY(settings.addTag(QStringLiteral("Travel"), {a}));
    settings.setEmbedded({embeddedUpdate(c, {QStringLiteral("wildlife")}),
                          embeddedUpdate(b, {QStringLiteral("travel")})});

    const auto rows = [&](const QStringList& paths) {
      QHash<QString, QVariantMap> byName;
      for (const QVariant& row : settings.organizationFor(paths)) {
        const QVariantMap map = row.toMap();
        byName.insert(map.value(QStringLiteral("kind")).toString() + QLatin1Char(':') +
                          map.value(QStringLiteral("name")).toString(),
                      map);
      }
      return byName;
    };
    const auto count = [](const QHash<QString, QVariantMap>& byName, const char* key) {
      return byName.value(QString::fromLatin1(key)).value(QStringLiteral("count"), -1).toInt();
    };
    auto all = rows({a, b, c});
    // Albums first, then tags, each listed whether or not a file holds it.
    const QVariantList ordered = settings.organizationFor({a});
    QCOMPARE(ordered.first().toMap().value(QStringLiteral("kind")).toString(), QStringLiteral("album"));
    QCOMPARE(ordered.last().toMap().value(QStringLiteral("kind")).toString(), QStringLiteral("tag"));
    QCOMPARE(count(all, "album:Trip"), 2);
    QCOMPARE(count(all, "album:Empty"), 0);
    // A local tag and the same keyword from a file count once per file, under
    // the local spelling.
    QCOMPARE(count(all, "tag:Travel"), 2);
    QVERIFY(!all.contains(QStringLiteral("tag:travel")));
    QCOMPARE(count(all, "tag:wildlife"), 1);
    QVERIFY(all.value(QStringLiteral("tag:wildlife")).value(QStringLiteral("fromFile")).toBool());
    QVERIFY(!all.value(QStringLiteral("tag:Travel")).value(QStringLiteral("fromFile")).toBool());
    auto pair = rows({a, b});
    QCOMPARE(count(pair, "album:Trip"), 2);
    QCOMPARE(count(pair, "tag:Travel"), 2);
    QCOMPARE(count(pair, "tag:wildlife"), 0);

    // Chips: albums for the file, and each tag with where it came from.
    QCOMPARE(settings.albumsForPath(a), QStringList{QStringLiteral("Trip")});
    QVERIFY(settings.albumsForPath(c).isEmpty());
    const auto sources = [&](const QString& path) {
      QStringList out;
      for (const QVariant& row : settings.tagSources(path)) {
        const QVariantMap map = row.toMap();
        out.append(map.value(QStringLiteral("name")).toString() +
                   (map.value(QStringLiteral("fromFile")).toBool() ? QStringLiteral(" (file)") : QString()));
      }
      return out;
    };
    QCOMPARE(sources(a), QStringList{QStringLiteral("Travel")});
    QCOMPARE(sources(b), QStringList{QStringLiteral("Travel (file)")});
    QCOMPARE(sources(c), QStringList{QStringLiteral("wildlife (file)")});
    // Tagged here as well, it is a local tag on that file.
    QVERIFY(settings.addTag(QStringLiteral("wildlife"), {c}));
    QCOMPARE(sources(c), QStringList{QStringLiteral("wildlife")});

    // Removing a chip for a keyword from a file writes a removal row and
    // leaves the file alone.
    const QByteArray before = fileHash(b);
    settings.removeTag(QStringLiteral("Travel"), {b});
    QVERIFY(sources(b).isEmpty());
    QCOMPARE(settings.organizationState().removedEmbeddedTags.value(QStringLiteral("Travel")).size(), 1);
    QCOMPARE(fileHash(b), before);
    QCOMPARE(count(rows({a, b}), "tag:Travel"), 1);
  }

  // A library with hundreds of keyword tags: typing a tag and drawing the
  // sidebar must not cost work per key that grows with every tag. Reading
  // tagNames rebuilt and re-sorted the whole list each time, and the tag
  // field read it on every key, which froze the window for minutes.
  void manyTagsStayQuickToTypeAndMatch() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    AppSettings settings;
    for (int index = 0; index < 40; ++index) QVERIFY(settings.createTag(QStringLiteral("Local/Tag number %1").arg(index)));
    // 3000 files, 620 keywords between them, a few on each file.
    QList<AppSettings::EmbeddedUpdate> batch;
    constexpr int kFiles = 3000;
    constexpr int kKeywords = 620;
    for (int file = 0; file < kFiles; ++file) {
      QStringList keywords;
      for (int pick = 0; pick < 4; ++pick) {
        const int keyword = (file * 7 + pick * 131) % kKeywords;
        keywords.append(QStringLiteral("Bulk/Group %1/Keyword %2").arg(keyword / 40).arg(keyword, 3, 10, QLatin1Char('0')));
      }
      batch.append(embeddedUpdate(dir.filePath(QStringLiteral("missing/%1.jpg").arg(file)), keywords));
    }
    settings.setEmbedded(batch);
    const QStringList names = settings.tagNames();
    QVERIFY2(names.size() > 600, qPrintable(QString::number(names.size())));

    // A 70-character entry typed a key at a time: per key, what the tag
    // field asks for.
    const QString typed = QStringLiteral("Bulk/Group 3/Keyword 1 and a few more words to make seventy chars");
    const QString entry = typed.leftJustified(70, QLatin1Char('x'));
    const QStringList present{names.at(5), names.at(9)};
    QElapsedTimer typing;
    typing.start();
    for (qsizetype length = 1; length <= entry.size(); ++length) {
      const QString prefix = entry.left(length);
      const QStringList found = settings.matchTags(prefix, present, 8);
      QVERIFY(found.size() <= 8);
      (void)settings.existingTag(prefix);
      (void)settings.tagNames();
    }
    const qint64 typingMs = typing.elapsed();

    // The sidebar's draw: the outline, then a count for every tag.
    QElapsedTimer drawing;
    drawing.start();
    const QVariantList outline = settings.tagOutline();
    int counted = 0;
    for (const QVariant& row : outline) counted += settings.tagItemCount(row.toMap().value(QStringLiteral("name")).toString());
    const qint64 drawingMs = drawing.elapsed();
    QVERIFY(counted > 0);
    // Organize for a selection of files.
    QElapsedTimer organizing;
    organizing.start();
    QStringList selection;
    for (int file = 0; file < 20; ++file) selection.append(dir.filePath(QStringLiteral("missing/%1.jpg").arg(file)));
    const QVariantList rows = settings.organizationFor(selection);
    const qint64 organizingMs = organizing.elapsed();
    QVERIFY(rows.size() >= names.size());
    qInfo("%lld tags: typing 70 keys %lld ms, sidebar counts %lld ms, organize %lld ms",
          static_cast<long long>(names.size()), static_cast<long long>(typingMs),
          static_cast<long long>(drawingMs), static_cast<long long>(organizingMs));
    // Generous for sanitizer builds; the old code took about 630 ms here.
    QVERIFY2(typingMs < 100, qPrintable(QString::number(typingMs)));
    QVERIFY2(drawingMs < 3000, qPrintable(QString::number(drawingMs)));
    QVERIFY2(organizingMs < 1000, qPrintable(QString::number(organizingMs)));

    // Still right after a change: the cached names follow it.
    QVERIFY(settings.createTag(QStringLiteral("Bulk/Group 3/Added later")));
    QVERIFY(settings.tagNames().contains(QStringLiteral("Bulk/Group 3/Added later")));
    QCOMPARE(settings.existingTag(QStringLiteral("bulk/group 3/added LATER")), QStringLiteral("Bulk/Group 3/Added later"));
    QCOMPARE(settings.matchTags(QStringLiteral("added lat")), QStringList{QStringLiteral("Bulk/Group 3/Added later")});
    QVERIFY(!settings.tagFromFile(QStringLiteral("Bulk/Group 3/Added later")));
    QVERIFY(settings.tagFromFile(QStringLiteral("Bulk/Group 3/Keyword 120")));
    const QString carrier = dir.filePath(QStringLiteral("missing/0.jpg"));
    const int before = settings.tagItemCount(QStringLiteral("Bulk/Group 0/Keyword 000"));
    settings.setEmbedded({embeddedUpdate(carrier, {})});
    QCOMPARE(settings.tagItemCount(QStringLiteral("Bulk/Group 0/Keyword 000")), before - 1);
    QVERIFY(settings.deleteTag(QStringLiteral("Bulk/Group 3/Added later")) >= 0);
    QVERIFY(!settings.tagNames().contains(QStringLiteral("Bulk/Group 3/Added later")));
    QVERIFY(settings.existingTag(QStringLiteral("Bulk/Group 3/Added later")).isEmpty());
  }

  // With the settings file unwritable, a change is not kept on screen to be
  // written later: the albums and tags stay as saved and the error says so.
  void organizationChangesThatCannotBeSavedDoNotStay() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    const QString media = dir.filePath(QStringLiteral("a.png"));
    {
      QFile file(media);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write("png");
    }
    AppSettings settings;
    QVERIFY(settings.createAlbum(QStringLiteral("Kept")));
    QVERIFY(settings.addToAlbum(QStringLiteral("Kept"), {media}));
    QVERIFY(settings.createTag(QStringLiteral("Travel/Japan")));
    QVERIFY(settings.organizationError().isEmpty());
    const int undoBefore = settings.latestUndoId();

    QSettings stored(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("omaroll"), QStringLiteral("omaroll"));
    stored.sync();
    const QString ini = stored.fileName();
    const QString saved = ini + QStringLiteral(".saved");
    QVERIFY(QFile::rename(ini, saved));
    QVERIFY(QDir().mkpath(ini)); // Deterministic write failure, even as root.
    auto restoreFile = qScopeGuard([&] {
      QDir().rmdir(ini);
      QFile::rename(saved, ini);
    });

    QVERIFY(!settings.createAlbum(QStringLiteral("ROtest")));
    QVERIFY(!settings.organizationError().isEmpty());
    QCOMPARE(settings.albumNames(), QStringList{QStringLiteral("Kept")});
    QVERIFY(!settings.createAlbumFor(QStringLiteral("Fresh"), {media}, true).value(QStringLiteral("created")).toBool());
    QCOMPARE(settings.albumNames(), QStringList{QStringLiteral("Kept")});
    QVERIFY(settings.createTagFor(QStringLiteral("New tag"), {media}).value(QStringLiteral("name")).toString().isEmpty());
    QVERIFY(!settings.tagNames().contains(QStringLiteral("New tag")));
    QVERIFY(!settings.createTag(QStringLiteral("Other")));
    QVERIFY(!settings.tagNames().contains(QStringLiteral("Other")));
    QVERIFY(!settings.renameAlbum(QStringLiteral("Kept"), QStringLiteral("Renamed")));
    QCOMPARE(settings.albumNames(), QStringList{QStringLiteral("Kept")});
    settings.deleteAlbum(QStringLiteral("Kept"));
    QCOMPARE(settings.albumNames(), QStringList{QStringLiteral("Kept")});
    settings.removeFromAlbum(QStringLiteral("Kept"), {media});
    QCOMPARE(settings.albumPaths(QStringLiteral("Kept")), QStringList{media});
    QVERIFY(!settings.addTag(QStringLiteral("Travel"), {media}));
    QVERIFY(settings.tagPaths(QStringLiteral("Travel")).isEmpty());
    QVERIFY(!settings.renameTag(QStringLiteral("Travel"), QStringLiteral("Trips")));
    settings.deleteTag(QStringLiteral("Travel"));
    QCOMPARE(settings.tagNames(), QStringList({QStringLiteral("Travel"), QStringLiteral("Travel/Japan")}));
    // Nothing to undo that never happened.
    QCOMPARE(settings.latestUndoId(), undoBefore);
    // An undo that cannot be saved leaves the change, and its step, in place.
    QVERIFY(settings.canUndo());
    QCOMPARE(settings.undo(), settings.organizationError());
    QVERIFY(settings.tagNames().contains(QStringLiteral("Travel/Japan")));
    QCOMPARE(settings.latestUndoId(), undoBefore);

    restoreFile.dismiss();
    QVERIFY(QDir().rmdir(ini));
    QVERIFY(QFile::rename(saved, ini));
    // Writable again: the next change saves, and the error goes. Nothing
    // that failed was waiting to be written with it.
    QVERIFY(settings.createAlbum(QStringLiteral("After")));
    QVERIFY(settings.organizationError().isEmpty());
    QCOMPARE(settings.albumNames(), QStringList({QStringLiteral("After"), QStringLiteral("Kept")}));
    AppSettings restarted;
    QCOMPARE(restarted.albumNames(), QStringList({QStringLiteral("After"), QStringLiteral("Kept")}));
    QCOMPARE(restarted.albumPaths(QStringLiteral("Kept")), QStringList{media});
    QCOMPARE(restarted.tagNames(), QStringList({QStringLiteral("Travel"), QStringLiteral("Travel/Japan")}));
  }

  // A save that fails stays the answer even when writing the old state back
  // works; and once saves work again, a sync with nothing to write does not
  // bring the old error back.
  void aFailedSaveStaysFailedWhenItsRollbackSaves() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    const QString media = dir.filePath(QStringLiteral("a.png"));
    {
      QFile file(media);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write("png");
    }
    AppSettings settings;
    QVERIFY(settings.createAlbum(QStringLiteral("Kept")));
    QSettings stored(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("omaroll"), QStringLiteral("omaroll"));
    stored.sync();
    const QString ini = stored.fileName();
    const QString saved = ini + QStringLiteral(".saved");
    QVERIFY(QFile::rename(ini, saved));
    QVERIFY(QDir().mkpath(ini));
    // Writable again the moment the first write is reported failed, so the
    // rollback's own write lands.
    auto fix = connect(&settings, &AppSettings::organizationErrorChanged, this, [&] {
      if (!settings.organizationError().isEmpty() && QFileInfo(ini).isDir()) {
        QDir().rmdir(ini);
        QFile::rename(saved, ini);
      }
    });
    const QVariantMap result = settings.createTagFor(QStringLiteral("Flaky"), {media});
    disconnect(fix);
    QVERIFY(QFileInfo(ini).isFile());
    QVERIFY(!result.value(QStringLiteral("created")).toBool());
    QVERIFY(result.value(QStringLiteral("name")).toString().isEmpty());
    QVERIFY(!settings.tagNames().contains(QStringLiteral("Flaky")));
    QVERIFY(!settings.organizationError().isEmpty());

    // Saving works again.
    QVERIFY(settings.createTag(QStringLiteral("Next")));
    QVERIFY(settings.organizationError().isEmpty());
    // Nothing to write: no error comes back.
    settings.relocatePath(dir.filePath(QStringLiteral("none.png")), dir.filePath(QStringLiteral("other.png")));
    QVERIFY(settings.organizationError().isEmpty());
    QVERIFY(settings.createAlbum(QStringLiteral("After")));
    QVERIFY(settings.organizationError().isEmpty());
  }

  // A file's album chips come in the same natural order as the album list.
  void albumsOnAFileSortNaturally() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    const QString media = dir.filePath(QStringLiteral("a.png"));
    {
      QFile file(media);
      QVERIFY(file.open(QIODevice::WriteOnly));
      file.write("png");
    }
    AppSettings settings;
    for (const char* name : {"Trip 10", "trip 2", "Trip 1"}) {
      QVERIFY(settings.createAlbum(QString::fromLatin1(name)));
      QVERIFY(settings.addToAlbum(QString::fromLatin1(name), {media}));
    }
    const QStringList expected{QStringLiteral("Trip 1"), QStringLiteral("trip 2"), QStringLiteral("Trip 10")};
    QCOMPARE(settings.albumsForPath(media), expected);
    QCOMPARE(settings.albumNames(), expected);
  }

  void matchTagsFindsWordStartsIgnoringCaseAndAccents() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    AppSettings settings;
    for (const char* name : {"Café/Paris", "Travel/Japan", "Night sky", "Unravel", "Paris"})
      QVERIFY(settings.createTag(QString::fromUtf8(name)));
    QCOMPARE(settings.matchTags(QStringLiteral("cafe")),
             QStringList({QString::fromUtf8("Café"), QString::fromUtf8("Café/Paris")}));
    // The whole name first, then the last level, in tree order within each.
    QCOMPARE(settings.matchTags(QStringLiteral("PAR")),
             QStringList({QStringLiteral("Paris"), QString::fromUtf8("Café/Paris")}));
    QCOMPARE(settings.matchTags(QStringLiteral("sky")), QStringList{QStringLiteral("Night sky")});
    // Only at word starts.
    QVERIFY(settings.matchTags(QStringLiteral("ravel")).isEmpty());
    QCOMPARE(settings.matchTags(QStringLiteral("travel/ja")), QStringList{QStringLiteral("Travel/Japan")});
    QCOMPARE(settings.matchTags(QStringLiteral("tra"), {QStringLiteral("travel")}),
             QStringList{QStringLiteral("Travel/Japan")});
    QVERIFY(settings.matchTags(QStringLiteral("  ")).isEmpty());
    for (int index = 0; index < 12; ++index) QVERIFY(settings.createTag(QStringLiteral("t%1").arg(index)));
    QCOMPARE(settings.matchTags(QStringLiteral("t")).size(), 8);
    QCOMPARE(settings.matchTags(QStringLiteral("t"), {}, 3).size(), 3);
  }

  // Numbers in tag and album names sort as numbers, wherever they are
  // listed: "Tag 2" before "Tag 10", at every level of the tree.
  void tagsAndAlbumsSortNumbersNaturally() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    AppSettings settings;
    for (const char* name : {"Trip", "Tag 10", "Tag 2", "tag 1", "Tag 02b", "Trip/Day 11", "Trip/Day 9"})
      QVERIFY(settings.createTag(QString::fromUtf8(name)));
    QCOMPARE(settings.tagNames(),
             QStringList({QStringLiteral("tag 1"), QStringLiteral("Tag 2"), QStringLiteral("Tag 02b"),
                          QStringLiteral("Tag 10"), QStringLiteral("Trip"), QStringLiteral("Trip/Day 9"),
                          QStringLiteral("Trip/Day 11")}));
    QStringList outline;
    for (const QVariant& row : settings.tagOutline()) outline.append(row.toMap().value("name").toString());
    QCOMPARE(outline, settings.tagNames());
    for (const char* name : {"Album 10", "album 9", "Album 100", "Beach"})
      QVERIFY(settings.createAlbum(QString::fromUtf8(name)));
    QCOMPARE(settings.albumNames(), QStringList({QStringLiteral("album 9"), QStringLiteral("Album 10"),
                                                 QStringLiteral("Album 100"), QStringLiteral("Beach")}));
    QVERIFY(TagNames::naturalCompare(u"a007", u"a7") != 0);
    QVERIFY(TagNames::naturalCompare(u"x9", u"x10") < 0);
    QVERIFY(TagNames::naturalCompare(u"x", u"x1") < 0);
    // Saved views list the same way.
    for (const char* name : {"View 10", "view 9", "View 1"})
      QVERIFY(settings.saveSmartCollection(QString::fromUtf8(name), {{QStringLiteral("kind"), 0}}));
    QCOMPARE(settings.smartCollectionNames(),
             QStringList({QStringLiteral("View 1"), QStringLiteral("view 9"), QStringLiteral("View 10")}));

    // A strict weak ordering over a tricky mixed set, so std::sort stays
    // sound: other scripts' digits, punctuation between '9' and 'A', case,
    // leading zeros and prefixes.
    const QStringList tricky{QStringLiteral("x5"), QStringLiteral("x:"), QString::fromUtf8("x٣"),
                             QStringLiteral("x10"), QStringLiteral("x05"), QStringLiteral("x5a"),
                             QStringLiteral("X5"), QStringLiteral("x"), QString::fromUtf8("x٢"),
                             QStringLiteral("a"), QStringLiteral("10"), QString::fromUtf8("٢"),
                             QStringLiteral("Tag 2"), QStringLiteral("tag 02"), QStringLiteral("Tag 10"),
                             QStringLiteral("x05a"), QStringLiteral("x5b"), QStringLiteral("x0"),
                             QStringLiteral("x00"), QString::fromUtf8("ｘ5")};
    const auto less = [](const QString& a, const QString& b) { return TagNames::naturalCompare(a, b) < 0; };
    const auto same = [&](const QString& a, const QString& b) { return !less(a, b) && !less(b, a); };
    for (const QString& a : tricky) {
      QVERIFY2(!less(a, a), qPrintable(a));
      for (const QString& b : tricky) {
        QVERIFY2(!(less(a, b) && less(b, a)), qPrintable(a + QStringLiteral(" / ") + b));
        QCOMPARE(TagNames::naturalCompare(a, b) < 0, TagNames::naturalCompare(b, a) > 0);
        for (const QString& c : tricky) {
          if (less(a, b) && less(b, c)) QVERIFY2(less(a, c), qPrintable(a + QStringLiteral(" < ") + b + QStringLiteral(" < ") + c));
          if (same(a, b) && same(b, c)) QVERIFY(same(a, c));
        }
      }
    }
    QStringList sorted = tricky;
    std::sort(sorted.begin(), sorted.end(), less);
    QVERIFY(std::is_sorted(sorted.begin(), sorted.end(), less));
    QVERIFY(less(QStringLiteral("x5"), QStringLiteral("x10")));
    QVERIFY(less(QStringLiteral("x5"), QStringLiteral("x:")));
  }

  void everyAlbumAndTagChangeIsOneUndoStep() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    const QString a = embeddedFixture(dir, QStringLiteral("a.png"));
    const QString b = embeddedFixture(dir, QStringLiteral("b.png"));
    AppSettings settings;
    const auto steps = [&] {
      int count = 0;
      for (const auto& step : settings.m_undoStack) count += step.isOrganization ? 1 : 0;
      return count;
    };

    // Albums: create with members is one step, and so is every change after.
    QVariantMap made = settings.createAlbumFor(QStringLiteral("Trip"), {a, b});
    QVERIFY(made.value(QStringLiteral("created")).toBool());
    QCOMPARE(made.value(QStringLiteral("count")).toInt(), 2);
    QCOMPARE(steps(), 1);
    QCOMPARE(settings.undo(), QStringLiteral("Removed new album Trip"));
    QVERIFY(settings.albumNames().isEmpty());
    QVERIFY(!settings.canUndo());
    // A name that exists, ignoring case, is used rather than created, and a
    // must-be-new create refuses it without changing anything.
    QVERIFY(settings.createAlbum(QStringLiteral("Trip")));
    QCOMPARE(settings.createAlbumFor(QStringLiteral("trip"), {a}).value(QStringLiteral("name")).toString(),
             QStringLiteral("Trip"));
    QCOMPARE(steps(), 2);
    QVERIFY(settings.createAlbumFor(QStringLiteral("TRIP"), {b}, true).value(QStringLiteral("name")).toString().isEmpty());
    QCOMPARE(steps(), 2);
    QCOMPARE(settings.undo(), QStringLiteral("Took 1 item out of Trip"));
    QVERIFY(settings.albumPaths(QStringLiteral("Trip")).isEmpty());
    QVERIFY(settings.addToAlbum(QStringLiteral("Trip"), {a, b}));
    // Adding again changes nothing and adds no step.
    const int before = steps();
    QVERIFY(!settings.addToAlbum(QStringLiteral("Trip"), {a}));
    QCOMPARE(steps(), before);
    settings.removeFromAlbum(QStringLiteral("Trip"), {a, b});
    QCOMPARE(settings.undo(), QStringLiteral("Put 2 items back in Trip"));
    QCOMPARE(settings.albumPaths(QStringLiteral("Trip")), QStringList({a, b}));
    // Rename and delete bring their saved views back too.
    QVERIFY(settings.saveSmartCollection(QStringLiteral("Trip view"), {{QStringLiteral("album"), QStringLiteral("Trip")}}));
    QVERIFY(settings.renameAlbum(QStringLiteral("Trip"), QStringLiteral("Holiday")));
    QCOMPARE(settings.smartCollection(QStringLiteral("Trip view")).value(QStringLiteral("album")).toString(),
             QStringLiteral("Holiday"));
    QCOMPARE(settings.undo(), QStringLiteral("Renamed album Holiday back to Trip"));
    QCOMPARE(settings.albumNames(), QStringList{QStringLiteral("Trip")});
    QCOMPARE(settings.smartCollection(QStringLiteral("Trip view")).value(QStringLiteral("album")).toString(),
             QStringLiteral("Trip"));
    QCOMPARE(settings.deleteAlbum(QStringLiteral("Trip")), 1);
    QVERIFY(settings.smartCollectionNames().isEmpty());
    QCOMPARE(settings.undo(), QStringLiteral("Put back album Trip"));
    QCOMPARE(settings.albumPaths(QStringLiteral("Trip")), QStringList({a, b}));
    QCOMPARE(settings.smartCollectionNames(), QStringList{QStringLiteral("Trip view")});

    // Tags, including a keyword from a file.
    settings.setEmbedded({embeddedUpdate(b, {QStringLiteral("Travel/Japan")})});
    made = settings.createTagFor(QStringLiteral("travel"), {a});
    // The keyword's tag exists already, so it is used, not created.
    QCOMPARE(made.value(QStringLiteral("name")).toString(), QStringLiteral("Travel"));
    QVERIFY(!made.value(QStringLiteral("created")).toBool());
    QCOMPARE(settings.tagPaths(QStringLiteral("Travel")), QStringList({a, b}));
    QCOMPARE(settings.undo(), QStringLiteral("Took tag Travel off 1 item"));
    QCOMPARE(settings.tagPaths(QStringLiteral("Travel")), QStringList{b});
    made = settings.createTagFor(QStringLiteral(" Night / sky "), {a, b});
    QCOMPARE(made.value(QStringLiteral("name")).toString(), QStringLiteral("Night/sky"));
    QVERIFY(made.value(QStringLiteral("created")).toBool());
    QCOMPARE(settings.undo(), QStringLiteral("Removed new tag Night/sky"));
    QVERIFY(!settings.tagNames().contains(QStringLiteral("Night")));
    QVERIFY(settings.addTag(QStringLiteral("Travel/Japan"), {a}));
    // Removing it from both: the local entry goes and the keyword is hidden
    // with a removal row, all in one step.
    settings.removeTag(QStringLiteral("Travel/Japan"), {a, b});
    QVERIFY(settings.tagsForPath(a).isEmpty());
    QVERIFY(settings.tagsForPath(b).isEmpty());
    QCOMPARE(settings.organizationState().removedEmbeddedTags.size(), 1);
    QCOMPARE(settings.undo(), QStringLiteral("Put back tag Travel/Japan on 2 items"));
    QCOMPARE(settings.tagsForPath(a), QStringList{QStringLiteral("Travel/Japan")});
    QCOMPARE(settings.tagsForPath(b), QStringList{QStringLiteral("Travel/Japan")});
    QVERIFY(settings.organizationState().removedEmbeddedTags.isEmpty());
    // Undo is saved: a restart sees the keyword again.
    {
      AppSettings restarted;
      restarted.setEmbedded({embeddedUpdate(b, {QStringLiteral("Travel/Japan")})});
      QCOMPARE(restarted.tagsForPath(b), QStringList{QStringLiteral("Travel/Japan")});
    }
    QVERIFY(settings.saveSmartCollection(QStringLiteral("Japan"), {{QStringLiteral("tag"), QStringLiteral("Travel/Japan")}}));
    QVERIFY(settings.renameTag(QStringLiteral("Travel"), QStringLiteral("Trips")));
    QCOMPARE(settings.tagsForPath(b), QStringList{QStringLiteral("Trips/Japan")});
    QCOMPARE(settings.undo(), QStringLiteral("Renamed tag Trips back to Travel"));
    QCOMPARE(settings.tagsForPath(b), QStringList{QStringLiteral("Travel/Japan")});
    QVERIFY(!settings.tagNames().contains(QStringLiteral("Trips")));
    QCOMPARE(settings.smartCollection(QStringLiteral("Japan")).value(QStringLiteral("tag")).toString(),
             QStringLiteral("Travel/Japan"));
    QCOMPARE(settings.deleteTag(QStringLiteral("Travel")), 1);
    QVERIFY(settings.tagsForPath(b).isEmpty());
    QCOMPARE(settings.undo(), QStringLiteral("Put back tag Travel"));
    QCOMPARE(settings.tagsForPath(a), QStringList{QStringLiteral("Travel/Japan")});
    QCOMPARE(settings.tagsForPath(b), QStringList{QStringLiteral("Travel/Japan")});
    QVERIFY(settings.smartCollectionNames().contains(QStringLiteral("Japan")));

    // Marks and organization share one history, newest first.
    settings.setRating({a}, 3);
    settings.removeTag(QStringLiteral("Travel/Japan"), {a});
    QCOMPARE(settings.undo(), QStringLiteral("Put back tag Travel/Japan on 1 item"));
    QCOMPARE(settings.rating(a), 3);
    settings.undo();
    QCOMPARE(settings.rating(a), 0);
    QVERIFY(settings.tagsForPath(a).contains(QStringLiteral("Travel/Japan")));

    // A restored backup makes organization steps stale; they go.
    const QString backup = dir.filePath(QStringLiteral("backup.json"));
    QVERIFY(settings.exportOrganization(backup).value(QStringLiteral("ok")).toBool());
    settings.removeTag(QStringLiteral("Travel/Japan"), {a});
    QVERIFY(steps() > 0);
    QVERIFY(settings.importOrganization(backup).value(QStringLiteral("ok")).toBool());
    QCOMPARE(steps(), 0);
    QVERIFY(settings.tagsForPath(a).contains(QStringLiteral("Travel/Japan")));
  }

  // A keyword hidden from a chip stays hidden through a rescan, a restart
  // and a backup round trip, and undo puts it back for all of them.
  void hiddenKeywordsSurviveARescanAndABackup() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    QVERIFY(QDir().mkpath(dir.filePath(QStringLiteral("library"))));
    const QString file = embeddedFixture(dir, QStringLiteral("library/bird.png"));
    const auto load = [&](AppSettings& settings) {
      settings.setEmbedded({embeddedUpdate(file, {QStringLiteral("kestrel"), QStringLiteral("wildlife")})});
    };
    const auto scan = [&] {
      return CaptureScanner::scan({{dir.filePath(QStringLiteral("library")), 2, CaptureRecord::Picture,
                                    CaptureRecord::Video}});
    };
    const QString backup = dir.filePath(QStringLiteral("backup.json"));
    {
      AppSettings settings;
      load(settings);
      settings.removeTag(QStringLiteral("kestrel"), {file});
      settings.waitForFingerprints();
      settings.reconcileTags(scan());
      load(settings);
      QCOMPARE(settings.tagsForPath(file), QStringList{QStringLiteral("wildlife")});
      QVERIFY(settings.exportOrganization(backup).value(QStringLiteral("ok")).toBool());
    }
    {
      AppSettings settings;
      load(settings);
      settings.reconcileTags(scan());
      QCOMPARE(settings.tagsForPath(file), QStringList{QStringLiteral("wildlife")});
      // Restoring the backup keeps it hidden.
      QVERIFY(settings.importOrganization(backup).value(QStringLiteral("ok")).toBool());
      QCOMPARE(settings.tagsForPath(file), QStringList{QStringLiteral("wildlife")});
      settings.removeTag(QStringLiteral("wildlife"), {file});
      QVERIFY(settings.tagsForPath(file).isEmpty());
      settings.reconcileTags(scan());
      QVERIFY(settings.tagsForPath(file).isEmpty());
      QCOMPARE(settings.undo(), QStringLiteral("Put back tag wildlife on 1 item"));
      settings.reconcileTags(scan());
      QCOMPARE(settings.tagsForPath(file), QStringList{QStringLiteral("wildlife")});
    }
  }

  // An undo step puts back only the saved views it changed itself.
  void undoLeavesViewsSavedOrDeletedAfterItAlone() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    const QString file = embeddedFixture(dir, QStringLiteral("a.png"));
    {
      AppSettings settings;
      // A view saved after a tag change survives undoing it, and a restart.
      QVERIFY(settings.createTagFor(QStringLiteral("Travel"), {file}).value(QStringLiteral("created")).toBool());
      QVERIFY(settings.saveSmartCollection(QStringLiteral("Later view"), {{QStringLiteral("favorite"), true}}));
      QCOMPARE(settings.undo(), QStringLiteral("Removed new tag Travel"));
      QVERIFY(!settings.tagNames().contains(QStringLiteral("Travel")));
      QCOMPARE(settings.smartCollectionNames(), QStringList{QStringLiteral("Later view")});
    }
    {
      AppSettings settings;
      QCOMPARE(settings.smartCollectionNames(), QStringList{QStringLiteral("Later view")});
      // A view deleted after a tag change stays deleted.
      QVERIFY(settings.saveSmartCollection(QStringLiteral("Gone"), {{QStringLiteral("favorite"), true}}));
      QVERIFY(settings.createTagFor(QStringLiteral("Food"), {file}).value(QStringLiteral("created")).toBool());
      settings.deleteSmartCollection(QStringLiteral("Gone"));
      QCOMPARE(settings.undo(), QStringLiteral("Removed new tag Food"));
      QVERIFY(!settings.smartCollectionNames().contains(QStringLiteral("Gone")));
      // A rename puts back the view it renamed, and leaves one saved since.
      QVERIFY(settings.createTag(QStringLiteral("Places/Japan")));
      QVERIFY(settings.addTag(QStringLiteral("Places/Japan"), {file}));
      QVERIFY(settings.saveSmartCollection(QStringLiteral("Japan"), {{QStringLiteral("tag"), QStringLiteral("Places/Japan")}}));
      QVERIFY(settings.renameTag(QStringLiteral("Places"), QStringLiteral("Trips")));
      QVERIFY(settings.saveSmartCollection(QStringLiteral("New"), {{QStringLiteral("tag"), QStringLiteral("Trips/Japan")}}));
      QCOMPARE(settings.undo(), QStringLiteral("Renamed tag Trips back to Places"));
      QCOMPARE(settings.smartCollection(QStringLiteral("Japan")).value(QStringLiteral("tag")).toString(),
               QStringLiteral("Places/Japan"));
      QCOMPARE(settings.smartCollection(QStringLiteral("New")).value(QStringLiteral("tag")).toString(),
               QStringLiteral("Trips/Japan"));
      QCOMPARE(settings.smartCollectionNames(),
               QStringList({QStringLiteral("Japan"), QStringLiteral("Later view"), QStringLiteral("New")}));
      // A view the rename changed and the user then edited keeps the edit.
      QVERIFY(settings.renameTag(QStringLiteral("Places"), QStringLiteral("Trips")));
      QCOMPARE(settings.smartCollection(QStringLiteral("Japan")).value(QStringLiteral("tag")).toString(),
               QStringLiteral("Trips/Japan"));
      const QVariantMap edited{{QStringLiteral("tag"), QStringLiteral("Trips/Japan")}, {QStringLiteral("favorite"), true}};
      QVERIFY(settings.saveSmartCollection(QStringLiteral("Japan"), edited));
      QCOMPARE(settings.undo(), QStringLiteral("Renamed tag Trips back to Places"));
      QVERIFY(settings.tagNames().contains(QStringLiteral("Places/Japan")));
      QCOMPARE(settings.smartCollection(QStringLiteral("Japan")), edited);
      // And one deleted after the rename stays deleted.
      QVERIFY(settings.saveSmartCollection(QStringLiteral("Japan"), {{QStringLiteral("tag"), QStringLiteral("Places/Japan")}}));
      QVERIFY(settings.renameTag(QStringLiteral("Places"), QStringLiteral("Trips")));
      settings.deleteSmartCollection(QStringLiteral("Japan"));
      QCOMPARE(settings.undo(), QStringLiteral("Renamed tag Trips back to Places"));
      QVERIFY(!settings.smartCollectionNames().contains(QStringLiteral("Japan")));
    }
  }

  // Undo snapshots share the organization with the live state; a rescan or
  // a fingerprint pass that changes nothing must not copy it away from them.
  void undoSnapshotsKeepSharingThroughAnUnchangedRescan() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    QVERIFY(QDir().mkpath(dir.filePath(QStringLiteral("library"))));
    const QString a = embeddedFixture(dir, QStringLiteral("library/a.png"));
    const QString b = embeddedFixture(dir, QStringLiteral("library/b.png"));
    const auto records = CaptureScanner::scan({{dir.filePath(QStringLiteral("library")), 2, CaptureRecord::Picture,
                                                CaptureRecord::Video}});
    AppSettings settings;
    settings.setEmbedded({embeddedUpdate(b, {QStringLiteral("Noise"), QStringLiteral("Keep")})});
    QVERIFY(settings.createAlbum(QStringLiteral("Trip")));
    QVERIFY(settings.addToAlbum(QStringLiteral("Trip"), {a}));
    QVERIFY(settings.createTag(QStringLiteral("Travel")));
    QVERIFY(settings.addTag(QStringLiteral("Travel"), {a}));
    settings.removeTag(QStringLiteral("Noise"), {b});
    settings.waitForFingerprints();
    settings.reconcileAlbums(records);
    settings.reconcileTags(records);
    settings.waitForFingerprints();
    // Three steps, each changing one map: tags, then albums, then hidden
    // rows. The maps a step left alone are the live ones, shared.
    QVERIFY(settings.addTag(QStringLiteral("Travel"), {b}));
    QVERIFY(settings.addToAlbum(QStringLiteral("Trip"), {b}));
    settings.removeTag(QStringLiteral("Keep"), {b});
    settings.waitForFingerprints();
    QVERIFY(settings.m_undoStack.size() >= 3);
    const auto& albumStep = settings.m_undoStack.at(settings.m_undoStack.size() - 2).organization;
    const auto& hideStep = settings.m_undoStack.constLast().organization;
    const auto shared = [&] {
      return albumStep.tags.isSharedWith(settings.m_tags) && hideStep.tags.isSharedWith(settings.m_tags) &&
             hideStep.albums.isSharedWith(settings.m_albums);
    };
    QVERIFY(shared());
    // Changing nothing writes nothing.
    QVERIFY(!settings.addToAlbum(QStringLiteral("Trip"), {b}));
    QVERIFY(!settings.addTag(QStringLiteral("Travel"), {b}));
    settings.removeTag(QStringLiteral("Absent"), {a});
    settings.removeFromAlbum(QStringLiteral("Trip"), {dir.filePath(QStringLiteral("none.png"))});
    QVERIFY(shared());
    const auto removed = settings.m_removedEmbeddedTags;
    for (int round = 0; round < 2; ++round) {
      settings.reconcileAlbums(records);
      settings.reconcileTags(records);
      settings.waitForFingerprints();
      QVERIFY2(shared(), qPrintable(QString::number(round)));
      QVERIFY(removed.isSharedWith(settings.m_removedEmbeddedTags));
    }
    // And the history is still there.
    QCOMPARE(settings.undo(), QStringLiteral("Put back tag Keep on 1 item"));
  }

  // A rescan that repairs a file moved outside Omaroll changes organization
  // the undo snapshots do not know, so it ends their history; undoing past
  // it would put the moved file back at its old path.
  void aRescanThatRepairsAMoveEndsOrganizationUndo() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    QVERIFY(QDir().mkpath(dir.filePath(QStringLiteral("library/sub"))));
    const QString a = embeddedFixture(dir, QStringLiteral("library/a.png"));
    const QString b = embeddedFixture(dir, QStringLiteral("library/b.png"));
    const auto scan = [&] {
      return CaptureScanner::scan({{dir.filePath(QStringLiteral("library")), 2, CaptureRecord::Picture,
                                    CaptureRecord::Video}});
    };
    AppSettings settings;
    QVERIFY(settings.createAlbum(QStringLiteral("Trip")));
    QVERIFY(settings.addToAlbum(QStringLiteral("Trip"), {b}));
    settings.reconcileAlbums(scan());
    settings.reconcileTags(scan());
    QVERIFY(settings.createTagFor(QStringLiteral("Travel"), {a}).value(QStringLiteral("created")).toBool());
    // An ordinary rescan keeps the history.
    settings.reconcileAlbums(scan());
    settings.reconcileTags(scan());
    QVERIFY(settings.canUndo());
    const QString moved = dir.filePath(QStringLiteral("library/sub/b.png"));
    QVERIFY(QFile::rename(b, moved));
    settings.reconcileAlbums(scan());
    QCOMPARE(settings.albumPaths(QStringLiteral("Trip")), QStringList{moved});
    QVERIFY(!settings.canUndo());
    QVERIFY(settings.undo().isEmpty());
    QCOMPARE(settings.albumPaths(QStringLiteral("Trip")), QStringList{moved});
  }

  // A create that is refused lets go of the snapshot it took.
  void aRefusedCreateHoldsNoSnapshot() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    AppSettings settings;
    QVERIFY(settings.createAlbum(QStringLiteral("Trip")));
    QVERIFY(settings.createTagFor(QStringLiteral("/ /"), {}).value(QStringLiteral("name")).toString().isEmpty());
    QVERIFY(settings.createTagFor(QStringLiteral("Trip"), {}, true).value(QStringLiteral("created")).toBool());
    QVERIFY(settings.createTagFor(QStringLiteral("trip"), {}, true).value(QStringLiteral("name")).toString().isEmpty());
    QVERIFY(settings.m_groupBefore.albums.isEmpty());
    QVERIFY(settings.m_groupBefore.tags.isEmpty());
  }

  void keywordsFromFilesAreReadOnceOffTheWindowThread() {
    MetadataSandbox sandbox("records \"$@\"\nprintf 'image\\n' >> \"$OMAROLL_METADATA_LOG\"\n");
    QVERIFY(sandbox.valid());
    QTemporaryDir profileDir;
    QVERIFY(profileDir.isValid());
    const auto profile = scratchProfile(profileDir);
    const QStringList paths = sandbox.addImages(40);
    const QStringList trip = sandbox.addImages(4, QStringLiteral("trip"));
    // darktable's sidecar names for half of them, Lightroom's for the trip.
    for (int index = 0; index < paths.size(); index += 2)
      writeSmallFile(paths.at(index) + QStringLiteral(".xmp"), sidecarPacket(QStringLiteral("Animals|Birds|kestrel"), 4, "Perched"));
    for (const QString& path : trip)
      writeSmallFile(QFileInfo(path).path() + QLatin1Char('/') + QFileInfo(path).completeBaseName() + QStringLiteral(".XMP"),
                     sidecarPacket(QStringLiteral("Places|Lake"), 0, {}));
    const int total = int(paths.size() + trip.size());

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QTRY_COMPARE_WITH_TIMEOUT(model.rowCount(), total, 5000);
    QCOMPARE(QFileInfo(model.recordAt(model.rowOf(paths.at(0))).sidecarPath).fileName(),
             QFileInfo(paths.at(0)).fileName() + QStringLiteral(".xmp"));
    QVERIFY(model.recordAt(model.rowOf(paths.at(1))).sidecarPath.isEmpty());
    const int reads = MediaMetadataIndex::s_embeddedReads.load();
    const int windowReads = MediaMetadataIndex::s_embeddedReadsOnWindowThread.load();
    QSignalSpy tags(&settings, &AppSettings::tagsChanged);
    {
      MediaMetadataIndex index(&model);
      QTRY_VERIFY_WITH_TIMEOUT(settings.tagPaths(QStringLiteral("Animals/Birds/kestrel")).size() == 20 && !index.indexing(),
                               10000);
      // One read and one progress count per file, with the date probe.
      QCOMPARE(index.total(), total);
      QCOMPARE(MediaMetadataIndex::s_embeddedReads.load() - reads, total);
      QCOMPARE(MediaMetadataIndex::s_embeddedReadsOnWindowThread.load(), windowReads);
      QCOMPARE(sandbox.log().count("image\n"), 2);
      QCOMPARE(settings.rating(paths.at(0)), 4);
      QCOMPARE(settings.caption(paths.at(0)), QStringLiteral("Perched"));
      QCOMPARE(model.recordAt(model.rowOf(paths.at(0))).rating, 4);
      QCOMPARE(settings.tagPaths(QStringLiteral("Places/Lake")).size(), trip.size());
      // Results reach the settings at most once a second.
      QVERIFY2(tags.size() <= 3, qPrintable(QString::number(tags.size())));
    }
    QVERIFY(QFileInfo(MediaMetadataIndex::embeddedCachePath()).isFile());
    QCOMPARE(QFileInfo(MediaMetadataIndex::embeddedCachePath()).permissions() &
                 (QFileDevice::ReadGroup | QFileDevice::ReadOther), QFileDevice::Permissions());

    {
      // The next launch reads nothing again, and shows the keywords before
      // its first scan lands.
      AppSettings second;
      CaptureModel fresh(&second);
      MediaMetadataIndex cached(&fresh);
      QVERIFY(fresh.rowCount() == 0);
      QCOMPARE(second.tagPaths(QStringLiteral("Animals/Birds/kestrel")).size(), 20);
      QTRY_COMPARE_WITH_TIMEOUT(fresh.rowCount(), total, 5000);
      QTest::qWait(300);
      QVERIFY(!cached.indexing());
      QCOMPARE(MediaMetadataIndex::s_embeddedReads.load() - reads, total);

      // An edited sidecar is read again on the next scan.
      const QString sidecar = paths.at(0) + QStringLiteral(".xmp");
      writeSmallFile(sidecar, sidecarPacket(QStringLiteral("Edited"), 2, "Changed"));
      QFile touched(sidecar);
      QVERIFY(touched.open(QIODevice::ReadWrite));
      QVERIFY(touched.setFileTime(QDateTime::currentDateTime().addSecs(5), QFileDevice::FileModificationTime));
      touched.close();
      fresh.refresh();
      QTRY_COMPARE_WITH_TIMEOUT(second.rating(paths.at(0)), 2, 5000);
      QCOMPARE(second.tagsForPath(paths.at(0)), QStringList{QStringLiteral("Edited")});
      QCOMPARE(MediaMetadataIndex::s_embeddedReads.load() - reads, total + 1);

      // A folder that leaves the library takes its keywords along.
      QVERIFY(QDir(sandbox.media() + QStringLiteral("/trip")).removeRecursively());
      fresh.refresh();
      QTRY_VERIFY_WITH_TIMEOUT(!second.tagNames().contains(QStringLiteral("Places/Lake")), 5000);
      // Saved without its description to keep the cache under its cap.
      cached.markEmbeddedPartialForTesting(paths.at(0));
      cached.saveCachesForTesting();
    }
    {
      // That file is read again on the next launch, so its caption returns;
      // the rest still come from the cache.
      const int before = MediaMetadataIndex::s_embeddedReads.load();
      AppSettings third;
      CaptureModel again(&third);
      MediaMetadataIndex reread(&again);
      QTRY_VERIFY_WITH_TIMEOUT(again.rowCount() > 0 && MediaMetadataIndex::s_embeddedReads.load() == before + 1 &&
                                   !reread.indexing(),
                               5000);
      QTRY_COMPARE_WITH_TIMEOUT(third.caption(paths.at(0)), QStringLiteral("Changed"), 5000);
      QTest::qWait(300);
      QCOMPARE(MediaMetadataIndex::s_embeddedReads.load(), before + 1);
    }
    QCOMPARE(MediaMetadataIndex::s_embeddedReadsOnWindowThread.load(), windowReads);
  }

  void anOlderCacheReadsOnlyFileData() {
    MetadataSandbox sandbox("records \"$@\"\nprintf 'image\\n' >> \"$OMAROLL_METADATA_LOG\"\n");
    QVERIFY(sandbox.valid());
    QTemporaryDir profileDir;
    QVERIFY(profileDir.isValid());
    const auto profile = scratchProfile(profileDir);
    const QStringList paths = sandbox.addImages(6);
    for (const QString& path : paths)
      writeSmallFile(path + QStringLiteral(".xmp"), sidecarPacket(QStringLiteral("Upgrade"), 3, {}));
    AppSettings settings;
    settings.setScanDownloads(false);
    // Dates only, as an older Omaroll cached them.
    settings.setReadEmbeddedMetadata(false);
    CaptureModel model(&settings);
    QTRY_COMPARE_WITH_TIMEOUT(model.rowCount(), paths.size(), 5000);
    const int reads = MediaMetadataIndex::s_embeddedReads.load();
    {
      MediaMetadataIndex dates(&model);
      QTRY_VERIFY_WITH_TIMEOUT(dates.completed() == paths.size() && !dates.indexing(), 5000);
      QCOMPARE(MediaMetadataIndex::s_embeddedReads.load(), reads);
      QVERIFY(settings.tagNames().isEmpty());
    }
    QCOMPARE(sandbox.log().count("image\n"), 1);
    QFile::remove(MediaMetadataIndex::embeddedCachePath());
    settings.setReadEmbeddedMetadata(true);
    {
      // Only the in-process reads are queued; ImageMagick does not run again.
      QElapsedTimer timer;
      timer.start();
      MediaMetadataIndex upgraded(&model);
      QTRY_VERIFY_WITH_TIMEOUT(settings.tagPaths(QStringLiteral("Upgrade")).size() == paths.size() && !upgraded.indexing(),
                               5000);
      qInfo() << "PERF re-read after cache upgrade ms" << timer.elapsed() << "files" << paths.size();
      QCOMPARE(upgraded.total(), paths.size());
      QCOMPARE(MediaMetadataIndex::s_embeddedReads.load() - reads, paths.size());
      // Turning reading off empties the layer at once.
      settings.setReadEmbeddedMetadata(false);
      QVERIFY(settings.tagNames().isEmpty());
      QCOMPARE(settings.rating(paths.first()), 0);
    }
    QCOMPARE(sandbox.log().count("image\n"), 1);
  }

  void embeddedCacheKeepsToItsCapAndNeverCrowdsDates() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray previousCache = qgetenv("XDG_CACHE_HOME");
    const auto restore = qScopeGuard([&] { qputenv("XDG_CACHE_HOME", previousCache); });
    QVERIFY(qputenv("XDG_CACHE_HOME", dir.filePath(QStringLiteral("cache")).toUtf8()));
    EmbeddedMetadata::Fields fields;
    for (int index = 0; index < EmbeddedMetadata::kMaximumKeywords; ++index)
      fields.keywords.append(QStringLiteral("%1 ").arg(index, 3, 10, QLatin1Char('0')) + QString(116, u'k'));
    fields.description = QString(500, u'd');
    fields.rating = 5;
    {
      MediaMetadataIndex cache(nullptr);
      for (int file = 0; file < 50'000; ++file) {
        cache.insertEmbeddedForTesting(QStringLiteral("/library/photo %1.jpg").arg(file), fields);
      }
      cache.saveCachesForTesting();
      QVERIFY(QFileInfo(MediaMetadataIndex::cachePath()).isFile());
      QVERIFY(QFileInfo(MediaMetadataIndex::embeddedCachePath()).isFile());
      QVERIFY(QFileInfo(MediaMetadataIndex::embeddedCachePath()).size() <= MediaMetadataIndex::kMaximumEmbeddedCacheBytes);
      // Only the file is trimmed: what is in memory keeps every entry and
      // every description, so no caption goes missing this session.
      QCOMPARE(cache.embeddedCacheSize(), 50'000);
      const auto oldest = cache.embeddedEntryForTesting(QStringLiteral("/library/photo 0.jpg"));
      QVERIFY(oldest.has_value());
      QCOMPARE(oldest->first, fields.description);
      QVERIFY(!oldest->second);
    }
    MediaMetadataIndex reloaded(nullptr);
    QVERIFY(reloaded.embeddedCacheSize() > 0 && reloaded.embeddedCacheSize() < 50'000);
    // An entry saved without its description is read again when next seen.
    // This fixture is far over the cap, so every kept entry lost its
    // description before any entry was dropped.
    int partial = 0;
    for (int file = 0; file < 50'000; ++file) {
      const auto entry = reloaded.embeddedEntryForTesting(QStringLiteral("/library/photo %1.jpg").arg(file));
      if (!entry) continue;
      QCOMPARE(entry->second, entry->first.isEmpty());
      partial += entry->second ? 1 : 0;
    }
    QCOMPARE(partial, reloaded.embeddedCacheSize());
  }

  void sidecarsAreMatchedToTheirFiles() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray packet = sidecarPacket(QStringLiteral("x"), 1, {});
    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(Qt::green);
    QVERIFY(image.save(dir.filePath(QStringLiteral("pair.jpg")), "JPG"));
    QVERIFY(image.save(dir.filePath(QStringLiteral("pair.png")), "PNG"));
    writeSmallFile(dir.filePath(QStringLiteral("pair.xmp")), packet);
    QVERIFY(image.save(dir.filePath(QStringLiteral("shot.png")), "PNG"));
    writeSmallFile(dir.filePath(QStringLiteral("shot.PNG.XMP")), packet);
    QVERIFY(image.save(dir.filePath(QStringLiteral("solo.jpg")), "JPG"));
    writeSmallFile(dir.filePath(QStringLiteral("solo.xmp")), packet);
    writeSmallFile(dir.filePath(QStringLiteral("clip.mp4")), "not really a video");
    writeSmallFile(dir.filePath(QStringLiteral("clip.mp4.xmp")), packet);
    const bool raws = CameraRaw::isRaw(QStringLiteral("cr2"));
    if (raws) {
      writeSmallFile(dir.filePath(QStringLiteral("IMG_1.CR2")), QByteArray(64, 'r'));
      QVERIFY(image.save(dir.filePath(QStringLiteral("IMG_1.JPG")), "JPG"));
      writeSmallFile(dir.filePath(QStringLiteral("IMG_1.xmp")), packet);
      writeSmallFile(dir.filePath(QStringLiteral("IMG_2.CR2")), QByteArray(64, 'r'));
      writeSmallFile(dir.filePath(QStringLiteral("IMG_2.NEF")), QByteArray(64, 'n'));
      writeSmallFile(dir.filePath(QStringLiteral("IMG_2.xmp")), packet);
    }
    QVERIFY(image.save(dir.filePath(QStringLiteral("loose.jpg")), "JPG"));
    QVERIFY(image.save(dir.filePath(QStringLiteral("loose")), "PNG"));
    writeSmallFile(dir.filePath(QStringLiteral("loose.xmp")), packet);
    const auto records = CaptureScanner::scan({{dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video}});
    const auto sidecar = [&](const QString& name) {
      for (const CaptureRecord& record : records)
        if (record.fileName == name) return QFileInfo(record.sidecarPath).fileName();
      return QStringLiteral("missing");
    };
    // Two media files share "pair", so neither takes "pair.xmp".
    QCOMPARE(sidecar(QStringLiteral("pair.jpg")), QString());
    QCOMPARE(sidecar(QStringLiteral("pair.png")), QString());
    QCOMPARE(sidecar(QStringLiteral("shot.png")), QStringLiteral("shot.PNG.XMP"));
    QCOMPARE(sidecar(QStringLiteral("solo.jpg")), QStringLiteral("solo.xmp"));
    QCOMPARE(sidecar(QStringLiteral("clip.mp4")), QStringLiteral("clip.mp4.xmp"));
    for (const CaptureRecord& record : records) {
      QVERIFY(!record.fileName.endsWith(QStringLiteral(".xmp"), Qt::CaseInsensitive));
      if (!record.sidecarPath.isEmpty()) {
        QVERIFY(record.sidecarBytes > 0);
        QVERIFY(record.sidecarModified > 0);
      }
    }
    if (raws) {
      // The raw of a RAW+JPEG pair takes the Lightroom sidecar; the JPEG never does.
      QCOMPARE(sidecar(QStringLiteral("IMG_1.CR2")), QStringLiteral("IMG_1.xmp"));
      QCOMPARE(sidecar(QStringLiteral("IMG_1.JPG")), QString());
      // Two raws with one base name: neither takes it, so renaming or
      // trashing one never carries off the other's.
      if (CameraRaw::isRaw(QStringLiteral("nef"))) {
        QCOMPARE(sidecar(QStringLiteral("IMG_2.CR2")), QString());
        QCOMPARE(sidecar(QStringLiteral("IMG_2.NEF")), QString());
        QCOMPARE(EmbeddedMetadata::findSidecar(dir.filePath(QStringLiteral("IMG_2.CR2"))), QString());
      }
      // The raw scanned first as an opened file still counts in its folder.
      const auto twice = CaptureScanner::scan({{dir.filePath(QStringLiteral("IMG_1.CR2")), 1, CaptureRecord::Picture,
                                                CaptureRecord::Video},
                                               {dir.path(), 1, CaptureRecord::Picture, CaptureRecord::Video}});
      for (const CaptureRecord& record : twice) {
        if (record.fileName == QStringLiteral("IMG_1.JPG")) QVERIFY(record.sidecarPath.isEmpty());
      }
    }
    // A picture with no extension shares the base name too.
    QCOMPARE(EmbeddedMetadata::findSidecar(dir.filePath(QStringLiteral("loose.jpg"))), QString());
    // An explicitly opened file finds its sidecar too.
    const auto opened = CaptureScanner::scan({{dir.filePath(QStringLiteral("shot.png")), 1, CaptureRecord::Picture,
                                               CaptureRecord::Video}});
    QCOMPARE(opened.size(), 1);
    QCOMPARE(QFileInfo(opened.first().sidecarPath).fileName(), QStringLiteral("shot.PNG.XMP"));
  }

  void sidecarsMoveWithTheirFileOnRenameAndTrash() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray packet = sidecarPacket(QStringLiteral("x"), 1, {});
    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(Qt::blue);
    const QString shot = dir.filePath(QStringLiteral("shot.png"));
    QVERIFY(image.save(shot, "PNG"));
    writeSmallFile(shot + QStringLiteral(".xmp"), packet);
    const QString solo = dir.filePath(QStringLiteral("solo.jpg"));
    QVERIFY(image.save(solo, "JPG"));
    writeSmallFile(dir.filePath(QStringLiteral("solo.XMP")), packet);
    const QString pairJpeg = dir.filePath(QStringLiteral("pair.jpg"));
    QVERIFY(image.save(pairJpeg, "JPG"));
    QVERIFY(image.save(dir.filePath(QStringLiteral("pair.png")), "PNG"));
    writeSmallFile(dir.filePath(QStringLiteral("pair.xmp")), packet);
    const QByteArray sidecarHash = fileHash(shot + QStringLiteral(".xmp"));

    ActionLauncher launcher;
    // Without a scan, only the exact names count: a JPEG's "<name>.xmp" may
    // be another file's, and finding out would mean listing the folder.
    QCOMPARE(launcher.sidecarCount(shot), 1);
    QCOMPARE(launcher.sidecarCount(solo), 0);
    QCOMPARE(launcher.sidecarCount(pairJpeg), 0);
    // A file no scan has seen, as in a viewer opened from the file manager,
    // gets its sidecar from a worker.
    {
      ActionLauncher viewerOnly;
      QCOMPARE(viewerOnly.sidecarCount(solo), 0);
      viewerOnly.findSidecarLater(solo);
      QTRY_COMPARE(viewerOnly.sidecarCount(solo), 1);
      viewerOnly.findSidecarLater(pairJpeg);
      viewerOnly.findSidecarLater(shot);
      QTRY_COMPARE(viewerOnly.sidecarCount(shot), 1);
      QCOMPARE(viewerOnly.sidecarCount(pairJpeg), 0);
    }
    // The library hands over what its scan recorded, by the scanner's rule.
    launcher.setSidecarLookup([](const QString& path) { return EmbeddedMetadata::findSidecar(path); });
    QCOMPARE(launcher.sidecarCount(shot), 1);
    QCOMPARE(launcher.sidecarCount(solo), 1);
    QCOMPARE(launcher.sidecarCount(pairJpeg), 0);
    QVariantMap renamed = launcher.renameFile(shot, QStringLiteral("renamed"));
    QVERIFY2(renamed.value(QStringLiteral("ok")).toBool(), qPrintable(renamed.value(QStringLiteral("error")).toString()));
    QCOMPARE(renamed.value(QStringLiteral("sidecars")).toInt(), 1);
    const QString moved = dir.filePath(QStringLiteral("renamed.png"));
    QVERIFY(!QFileInfo::exists(shot + QStringLiteral(".xmp")));
    // Moved, not rewritten.
    QCOMPARE(fileHash(moved + QStringLiteral(".xmp")), sidecarHash);
    QVERIFY(launcher.renameFile(solo, QStringLiteral("alone")).value(QStringLiteral("ok")).toBool());
    QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("alone.XMP"))));
    // A sidecar shared by base name stays put.
    QVERIFY(launcher.renameFile(pairJpeg, QStringLiteral("single")).value(QStringLiteral("ok")).toBool());
    QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("pair.xmp"))));
    // A name its sidecar cannot take refuses the rename, and nothing moves.
    writeSmallFile(dir.filePath(QStringLiteral("taken.png.xmp")), packet);
    const QVariantMap refused = launcher.renameFile(moved, QStringLiteral("taken"));
    QVERIFY(!refused.value(QStringLiteral("ok")).toBool());
    QVERIFY(QFileInfo::exists(moved));
    QVERIFY(QFileInfo::exists(moved + QStringLiteral(".xmp")));

    if (CameraRaw::isRaw(QStringLiteral("cr2"))) {
      const QString raw = dir.filePath(QStringLiteral("IMG_1.CR2"));
      writeSmallFile(raw, QByteArray(64, 'r'));
      QVERIFY(image.save(dir.filePath(QStringLiteral("IMG_1.JPG")), "JPG"));
      writeSmallFile(dir.filePath(QStringLiteral("IMG_1.xmp")), packet);
      QCOMPARE(launcher.sidecarCount(dir.filePath(QStringLiteral("IMG_1.JPG"))), 0);
      QVERIFY(launcher.renameFile(raw, QStringLiteral("Trip")).value(QStringLiteral("ok")).toBool());
      QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("Trip.xmp"))));
      QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("IMG_1.xmp"))));
    }

    // Trash takes the sidecar along, and undo brings both back.
    AppSettings settings;
    const QVariantMap record = launcher.trashCaptured(launcher.captureFileAction(moved, {}));
    QVERIFY(!record.value(QStringLiteral("trashPath")).toString().isEmpty());
    QCOMPARE(record.value(QStringLiteral("sidecars")).toList().size(), 1);
    QVERIFY(!QFileInfo::exists(moved));
    QVERIFY(!QFileInfo::exists(moved + QStringLiteral(".xmp")));
    QVERIFY(settings.pushTrashUndo({record}) > 0);
    settings.undo();
    QVERIFY(QFileInfo::exists(moved));
    QCOMPARE(fileHash(moved + QStringLiteral(".xmp")), sidecarHash);

    // A sidecar whose name was taken meanwhile stays in the Trash, and the
    // undo says so rather than claiming a full restore.
    const QVariantMap again = launcher.trashCaptured(launcher.captureFileAction(moved, {}));
    QCOMPARE(again.value(QStringLiteral("sidecars")).toList().size(), 1);
    writeSmallFile(moved + QStringLiteral(".xmp"), "someone else's");
    QVERIFY(settings.pushTrashUndo({again}) > 0);
    QCOMPARE(settings.undo(),
             QStringLiteral("Restored renamed.png; its sidecar stayed in Trash because renamed.png.xmp exists"));
    QVERIFY(QFileInfo::exists(moved));
    QCOMPARE(fileHash(moved + QStringLiteral(".xmp")), QCryptographicHash::hash("someone else's", QCryptographicHash::Sha256));
    QVERIFY(QFileInfo::exists(again.value(QStringLiteral("sidecars")).toList().first().toMap()
                                  .value(QStringLiteral("trashPath")).toString()));
  }

  void movingAndCopyingToAFolderTakeTheSidecar() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString from = dir.filePath(QStringLiteral("from"));
    const QString to = dir.filePath(QStringLiteral("to"));
    QVERIFY(QDir().mkpath(from) && QDir().mkpath(to));
    const QByteArray packet = sidecarPacket(QStringLiteral("x"), 1, {});
    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(Qt::red);
    ActionLauncher launcher;
    const auto transfer = [&](const QString& path, bool copy) {
      QVariantMap target = launcher.captureFileAction(path, {});
      return ActionLauncher::transferCapturedFile(target, to, copy, launcher.sidecarFiles(path));
    };

    // Moved with its file, and renamed with it when the file takes "(2)".
    const QString shot = from + QStringLiteral("/shot.png");
    QVERIFY(image.save(shot, "PNG"));
    writeSmallFile(shot + QStringLiteral(".xmp"), packet);
    QVERIFY(image.save(to + QStringLiteral("/shot.png"), "PNG"));
    QVariantMap result = transfer(shot, false);
    QVERIFY(result.value(QStringLiteral("ok")).toBool());
    QCOMPARE(result.value(QStringLiteral("fileName")).toString(), QStringLiteral("shot (2).png"));
    QCOMPARE(result.value(QStringLiteral("sidecars")).toInt(), 1);
    QVERIFY(result.value(QStringLiteral("sidecarNote")).toString().isEmpty());
    QVERIFY(QFileInfo::exists(to + QStringLiteral("/shot (2).png.xmp")));
    QVERIFY(!QFileInfo::exists(shot + QStringLiteral(".xmp")));

    // A sidecar whose name is taken there stays; the file moves anyway.
    const QString kept = from + QStringLiteral("/kept.png");
    QVERIFY(image.save(kept, "PNG"));
    writeSmallFile(kept + QStringLiteral(".xmp"), packet);
    writeSmallFile(to + QStringLiteral("/kept.png.xmp"), "theirs");
    result = transfer(kept, false);
    QVERIFY(result.value(QStringLiteral("ok")).toBool());
    QVERIFY(QFileInfo::exists(to + QStringLiteral("/kept.png")));
    QCOMPARE(result.value(QStringLiteral("sidecars")).toInt(), 0);
    QCOMPARE(result.value(QStringLiteral("sidecarNote")).toString(),
             QStringLiteral("Its sidecar stayed because kept.png.xmp is already there"));
    QVERIFY(QFileInfo::exists(kept + QStringLiteral(".xmp")));
    QCOMPARE(fileHash(to + QStringLiteral("/kept.png.xmp")), QCryptographicHash::hash("theirs", QCryptographicHash::Sha256));

    // A copy copies it, and leaves the original where it was.
    const QString copied = from + QStringLiteral("/copied.png");
    QVERIFY(image.save(copied, "PNG"));
    writeSmallFile(copied + QStringLiteral(".xmp"), packet);
    result = transfer(copied, true);
    QVERIFY(result.value(QStringLiteral("ok")).toBool());
    QCOMPARE(result.value(QStringLiteral("sidecars")).toInt(), 1);
    QCOMPARE(fileHash(to + QStringLiteral("/copied.png.xmp")), fileHash(copied + QStringLiteral(".xmp")));

    // A raw's Lightroom sidecar follows the base name. Who owns "<name>.xmp"
    // takes a folder listing, so it comes from the scan or, as here, a worker.
    if (CameraRaw::isRaw(QStringLiteral("cr2"))) {
      const QString raw = from + QStringLiteral("/IMG_7.CR2");
      writeSmallFile(raw, QByteArray(64, 'r'));
      writeSmallFile(from + QStringLiteral("/IMG_7.xmp"), packet);
      writeSmallFile(to + QStringLiteral("/IMG_7.CR2"), QByteArray(64, 'o'));
      QCOMPARE(launcher.sidecarCount(raw), 0);
      launcher.findSidecarLater(raw);
      QTRY_COMPARE(launcher.sidecarCount(raw), 1);
      result = transfer(raw, false);
      QVERIFY(result.value(QStringLiteral("ok")).toBool());
      QCOMPARE(result.value(QStringLiteral("sidecars")).toInt(), 1);
      QVERIFY(QFileInfo::exists(to + QStringLiteral("/IMG_7 (2).xmp")));
    }
  }

  void readsForFilesThatLeftAreNotDelivered() {
    MetadataSandbox sandbox("records \"$@\"\nprintf 'image\\n' >> \"$OMAROLL_METADATA_LOG\"\n");
    QVERIFY(sandbox.valid());
    QTemporaryDir profileDir;
    QVERIFY(profileDir.isValid());
    const auto profile = scratchProfile(profileDir);
    const QStringList paths = sandbox.addImages(2);
    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QTRY_COMPARE_WITH_TIMEOUT(model.rowCount(), paths.size(), 5000);
    MediaMetadataIndex index(&model);
    QTRY_VERIFY_WITH_TIMEOUT(!index.indexing(), 5000);
    // Two reads finished and wait for delivery; one file is no longer in the
    // library when the scan's sync runs.
    EmbeddedMetadata::Fields ghost;
    ghost.keywords = {QStringLiteral("Ghost")};
    ghost.rating = 5;
    EmbeddedMetadata::Fields here;
    here.keywords = {QStringLiteral("Here")};
    index.adoptEmbeddedForTesting(paths.at(0) + QStringLiteral(".gone.png"), ghost);
    index.adoptEmbeddedForTesting(paths.at(1), here);
    index.syncForTesting();
    QVERIFY(!settings.tagNames().contains(QStringLiteral("Ghost")));
    QCOMPARE(settings.rating(paths.at(0) + QStringLiteral(".gone.png")), 0);
    QCOMPARE(settings.tagsForPath(paths.at(1)), QStringList{QStringLiteral("Here")});
  }

  void applyMarksCoalescesRunsAndEmitsOnlyChangedRoles() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    const QString root = dir.filePath(QStringLiteral("library"));
    QVERIFY(QDir().mkpath(root));
    const QList<QByteArray> envNames = {"XDG_PICTURES_DIR", "XDG_VIDEOS_DIR",
                                        "OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR",
                                        "OMARCHY_SCREENRECORD_DIR"};
    QHash<QByteArray, QByteArray> savedEnv;
    for (const QByteArray& name : envNames) {
      savedEnv.insert(name, qgetenv(name.constData()));
      QVERIFY(qputenv(name.constData(), root.toUtf8()));
    }
    const auto restoreEnv = qScopeGuard([&savedEnv] {
      for (auto it = savedEnv.cbegin(); it != savedEnv.cend(); ++it) {
        if (it.value().isEmpty()) qunsetenv(it.key().constData());
        else qputenv(it.key().constData(), it.value());
      }
    });
    for (int i = 0; i < 6; ++i) {
      const QString file = root + QStringLiteral("/shot_%1.png").arg(i);
      QImage image(8, 8, QImage::Format_RGB32);
      image.fill(Qt::blue);
      QVERIFY(image.save(file, "PNG"));
    }

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QTRY_COMPARE_WITH_TIMEOUT(model.rowCount(), 6, 5000);
    CaptureFilterModel filter;
    filter.setSourceModel(&model);
    QCOMPARE(filter.rowCount(), 6);

    QSignalSpy dataChanged(&model, &QAbstractItemModel::dataChanged);
    QSignalSpy foldersChanged(&filter, &CaptureFilterModel::foldersChanged);
    QSignalSpy countChanged(&filter, &CaptureFilterModel::countChanged);

    // Update ratings and captions for a contiguous run of 3 rows; hidden and
    // favorite stay untouched.
    QList<AppSettings::EmbeddedUpdate> batch;
    for (int row = 1; row <= 3; ++row) {
      const QString path = model.recordAt(row).path;
      batch.append(embeddedUpdate(path, {QStringLiteral("Trip")}, 4, QStringLiteral("Scenic")));
    }
    settings.setEmbedded(batch);
    QTest::qWait(50);

    QCOMPARE(dataChanged.size(), 1);
    const QModelIndex topLeft = dataChanged.at(0).at(0).toModelIndex();
    const QModelIndex bottomRight = dataChanged.at(0).at(1).toModelIndex();
    const QList<int> roles = dataChanged.at(0).at(2).value<QList<int>>();
    QCOMPARE(topLeft.row(), 1);
    QCOMPARE(bottomRight.row(), 3);
    QVERIFY(roles.contains(CaptureRoles::RatingRole));
    QVERIFY(roles.contains(CaptureRoles::CaptionRole));
    QVERIFY(!roles.contains(CaptureRoles::HiddenRole));
    QVERIFY(!roles.contains(CaptureRoles::FavoriteRole));
    QCOMPARE(foldersChanged.size(), 0);
    QCOMPARE(countChanged.size(), 0);

    // Lazy organization index must still answer tag searches immediately.
    filter.setSearchText(QStringLiteral("trip"));
    QCOMPARE(filter.rowCount(), 3);
    // And updating tags while a search is active refreshes results live.
    const QString extraPath = model.recordAt(5).path;
    settings.setEmbedded({embeddedUpdate(extraPath, {QStringLiteral("Trip")})});
    QCOMPARE(filter.rowCount(), 4);
  }

  void duplicateIndexSkipsFullHashWhenPrefixDiffers() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    const QString root = dir.filePath(QStringLiteral("library"));
    QVERIFY(QDir().mkpath(root));
    const QList<QByteArray> envNames = {"XDG_PICTURES_DIR", "XDG_VIDEOS_DIR",
                                        "OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR",
                                        "OMARCHY_SCREENRECORD_DIR"};
    QHash<QByteArray, QByteArray> savedEnv;
    for (const QByteArray& name : envNames) {
      savedEnv.insert(name, qgetenv(name.constData()));
      QVERIFY(qputenv(name.constData(), root.toUtf8()));
    }
    const auto restoreEnv = qScopeGuard([&savedEnv] {
      for (auto it = savedEnv.cbegin(); it != savedEnv.cend(); ++it) {
        if (it.value().isEmpty()) qunsetenv(it.key().constData());
        else qputenv(it.key().constData(), it.value());
      }
    });

    const QByteArray bodyA(128 * 1024, 'A');
    QByteArray bodyB = bodyA;
    bodyB[16] = 'B';
    QByteArray bodyC = bodyA;
    bodyC[16] = 'C';
    writeSmallFile(root + QStringLiteral("/dup1.png"), bodyA);
    writeSmallFile(root + QStringLiteral("/dup2.png"), bodyA);
    writeSmallFile(root + QStringLiteral("/diff1.png"), bodyB);
    writeSmallFile(root + QStringLiteral("/diff2.png"), bodyC);

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QTRY_COMPARE_WITH_TIMEOUT(model.rowCount(), 4, 5000);

    DuplicateIndex duplicates(&model);
    duplicates.setActive(true);
    QTRY_VERIFY_WITH_TIMEOUT(duplicates.ready() && !duplicates.scanning(), 5000);
    QCOMPARE(duplicates.total(), 4);
    QCOMPARE(duplicates.completed(), 4);
    QCOMPARE(duplicates.groupCount(), 1);
    QCOMPARE(duplicates.duplicateCount(), 2);
    // Only the two files with a matching 64 KiB prefix needed a full SHA-256 pass.
    QCOMPARE(duplicates.lastHashed(), 2);
  }

  void inProcessMetadataReadsJpegWebpTiffMp4AndMkvWithoutSubprocesses() {
    // Build a minimal little-endian TIFF containing IFD0 (Make, Model, ExifIFD)
    // and Exif IFD (DateTimeOriginal, LensModel).
    const auto makeTiffExif = []() -> QByteArray {
      QByteArray out;
      const auto pushU16 = [&out](quint16 v) {
        out.append(char(v & 0xFF));
        out.append(char((v >> 8) & 0xFF));
      };
      const auto pushU32 = [&out](quint32 v) {
        out.append(char(v & 0xFF));
        out.append(char((v >> 8) & 0xFF));
        out.append(char((v >> 16) & 0xFF));
        out.append(char((v >> 24) & 0xFF));
      };
      const QByteArray make("Fujifilm\0", 9);
      const QByteArray model("X-T5\0", 5);
      const QByteArray dt("2024:07:15 14:30:05\0", 20);
      const QByteArray lens("XF 23mm f/2\0", 12);
      // Header (8) + IFD0 (2 + 3*12 + 4 = 42 -> offset 50) + ExifIFD (2 + 2*12 + 4 = 30 -> offset 80)
      const quint32 exifIfdOff = 50;
      const quint32 makeOff = 80;
      const quint32 modelOff = makeOff + quint32(make.size());
      const quint32 dtOff = modelOff + quint32(model.size());
      const quint32 lensOff = dtOff + quint32(dt.size());

      out.append("II", 2);
      pushU16(42);
      pushU32(8);
      // IFD0: 3 entries
      pushU16(3);
      pushU16(0x010F); pushU16(2); pushU32(quint32(make.size())); pushU32(makeOff);
      pushU16(0x0110); pushU16(2); pushU32(quint32(model.size())); pushU32(modelOff);
      pushU16(0x8769); pushU16(4); pushU32(1); pushU32(exifIfdOff);
      pushU32(0);
      // Exif IFD: 2 entries
      pushU16(2);
      pushU16(0x9003); pushU16(2); pushU32(quint32(dt.size())); pushU32(dtOff);
      pushU16(0xA434); pushU16(2); pushU32(quint32(lens.size())); pushU32(lensOff);
      pushU32(0);
      out.append(make);
      out.append(model);
      out.append(dt);
      out.append(lens);
      return out;
    };

    const QByteArray tiff = makeTiffExif();

    // Minimal JPEG with APP1 Exif + EOI
    QByteArray jpeg = QByteArrayLiteral("\xFF\xD8\xFF\xE1");
    const QByteArray exifPayload = QByteArrayLiteral("Exif\0\0") + tiff;
    const quint16 app1Len = quint16(exifPayload.size() + 2);
    jpeg.append(char((app1Len >> 8) & 0xFF));
    jpeg.append(char(app1Len & 0xFF));
    jpeg.append(exifPayload);
    jpeg.append(QByteArrayLiteral("\xFF\xD9"));

    // Minimal WebP with EXIF chunk
    QByteArray webp = QByteArrayLiteral("RIFF");
    const quint32 riffPayload = quint32(4 + 8 + tiff.size() + (tiff.size() & 1));
    webp.append(char(riffPayload & 0xFF));
    webp.append(char((riffPayload >> 8) & 0xFF));
    webp.append(char((riffPayload >> 16) & 0xFF));
    webp.append(char((riffPayload >> 24) & 0xFF));
    webp.append("WEBPEXIF");
    const quint32 exifLen = quint32(tiff.size());
    webp.append(char(exifLen & 0xFF));
    webp.append(char((exifLen >> 8) & 0xFF));
    webp.append(char((exifLen >> 16) & 0xFF));
    webp.append(char((exifLen >> 24) & 0xFF));
    webp.append(tiff);
    if (tiff.size() & 1) webp.append('\0');

    // Minimal MP4 with ftyp + moov(mvhd + meta(keys+ilst))
    const auto box = [](const char type[4], const QByteArray& payload) {
      QByteArray b;
      const quint32 size = quint32(8 + payload.size());
      b.append(char((size >> 24) & 0xFF));
      b.append(char((size >> 16) & 0xFF));
      b.append(char((size >> 8) & 0xFF));
      b.append(char(size & 0xFF));
      b.append(type, 4);
      b.append(payload);
      return b;
    };
    const auto keyEntry = [](const QByteArray& name) {
      QByteArray k;
      const quint32 size = quint32(8 + name.size());
      k.append(char((size >> 24) & 0xFF));
      k.append(char((size >> 16) & 0xFF));
      k.append(char((size >> 8) & 0xFF));
      k.append(char(size & 0xFF));
      k.append("mdta", 4);
      k.append(name);
      return k;
    };
    const auto ilstEntry = [&](quint32 index, const QByteArray& utf8) {
      QByteArray dataPayload(8, '\0');
      dataPayload[3] = 1; // UTF-8
      dataPayload.append(utf8);
      const QByteArray dataBox = box("data", dataPayload);
      char idxBytes[4] = {char((index >> 24) & 0xFF), char((index >> 16) & 0xFF),
                          char((index >> 8) & 0xFF), char(index & 0xFF)};
      return box(idxBytes, dataBox);
    };
    // 2023-06-01T12:00:00Z -> unix 1685620800 -> mac epoch + 2082844800 = 3768465600
    QByteArray mvhd(24, '\0');
    const quint32 macTime = 3768465600U;
    mvhd[4] = char((macTime >> 24) & 0xFF);
    mvhd[5] = char((macTime >> 16) & 0xFF);
    mvhd[6] = char((macTime >> 8) & 0xFF);
    mvhd[7] = char(macTime & 0xFF);
    QByteArray keysPayload(8, '\0');
    keysPayload[7] = 2;
    keysPayload.append(keyEntry("com.apple.quicktime.make"));
    keysPayload.append(keyEntry("com.apple.quicktime.model"));
    const QByteArray ilstPayload = ilstEntry(1, "Apple") + ilstEntry(2, "iPhone 15");
    QByteArray metaPayload(4, '\0');
    metaPayload.append(box("keys", keysPayload));
    metaPayload.append(box("ilst", ilstPayload));
    const QByteArray mp4 =
        box("ftyp", QByteArrayLiteral("isom\0\0\x02\0isom")) +
        box("moov", box("mvhd", mvhd) + box("meta", metaPayload));

    // Minimal MKV with EBML + Segment(Info(DateUTC))
    const auto ebmlElem = [](const QByteArray& id, const QByteArray& payload) {
      QByteArray e = id;
      Q_ASSERT(payload.size() < 127);
      e.append(char(0x80 | payload.size()));
      e.append(payload);
      return e;
    };
    // 2022-01-01T00:00:00Z -> 21 years after 2001-01-01 (5 leap years: 04,08,12,16,20)
    // = (21 * 365 + 5) * 86400 = 662688000s = 662688000000000000 ns
    const qint64 mkvNanos = 662688000LL * 1'000'000'000LL;
    QByteArray dateUtc(8, '\0');
    for (int i = 0; i < 8; ++i) dateUtc[7 - i] = char((mkvNanos >> (i * 8)) & 0xFF);
    const QByteArray mkv =
        ebmlElem(QByteArrayLiteral("\x1A\x45\xDF\xA3"), QByteArrayLiteral("\x42\x86\x81\x01")) +
        ebmlElem(QByteArrayLiteral("\x18\x53\x80\x67"),
                 ebmlElem(QByteArrayLiteral("\x15\x49\xA9\x66"),
                          ebmlElem(QByteArrayLiteral("\x44\x61"), dateUtc)));

    // Run MediaMetadataIndex with an empty PATH (no magick, no ffprobe).
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto profile = scratchProfile(dir);
    const QString root = dir.filePath(QStringLiteral("library"));
    const QString emptyBin = dir.filePath(QStringLiteral("empty-bin"));
    QVERIFY(QDir().mkpath(root));
    QVERIFY(QDir().mkpath(emptyBin));

    const QList<QByteArray> envNames = {"PATH", "XDG_CACHE_HOME", "XDG_PICTURES_DIR",
                                        "XDG_VIDEOS_DIR", "OMASNAP_SCREENSHOT_DIR",
                                        "OMARCHY_SCREENSHOT_DIR", "OMARCHY_SCREENRECORD_DIR"};
    QHash<QByteArray, QByteArray> savedEnv;
    for (const QByteArray& name : envNames) savedEnv.insert(name, qgetenv(name.constData()));
    const auto restoreEnv = qScopeGuard([&savedEnv] {
      for (auto it = savedEnv.cbegin(); it != savedEnv.cend(); ++it) {
        if (it.value().isNull()) qunsetenv(it.key().constData());
        else qputenv(it.key().constData(), it.value());
      }
    });
    QVERIFY(qputenv("PATH", emptyBin.toUtf8()));
    QVERIFY(qputenv("XDG_CACHE_HOME", dir.filePath(QStringLiteral("cache")).toUtf8()));
    for (const char* name : {"XDG_PICTURES_DIR", "XDG_VIDEOS_DIR", "OMASNAP_SCREENSHOT_DIR",
                             "OMARCHY_SCREENSHOT_DIR", "OMARCHY_SCREENRECORD_DIR"}) {
      QVERIFY(qputenv(name, root.toUtf8()));
    }

    const QString jpgPath = root + QStringLiteral("/cam.jpg");
    const QString webpPath = root + QStringLiteral("/cam.webp");
    const QString tifPath = root + QStringLiteral("/cam.tif");
    const QString mp4Path = root + QStringLiteral("/clip.mp4");
    const QString mkvPath = root + QStringLiteral("/clip.mkv");
    writeSmallFile(jpgPath, jpeg);
    writeSmallFile(webpPath, webp);
    writeSmallFile(tifPath, tiff);
    writeSmallFile(mp4Path, mp4);
    writeSmallFile(mkvPath, mkv);

    AppSettings settings;
    settings.setScanDownloads(false);
    CaptureModel model(&settings);
    QTRY_COMPARE_WITH_TIMEOUT(model.rowCount(), 5, 5000);
    MediaMetadataIndex index(&model);
    QTRY_VERIFY_WITH_TIMEOUT(!index.indexing() && index.completed() == 5, 10000);

    const QDateTime expectedPhoto(QDate(2024, 7, 15), QTime(14, 30, 5));
    for (const QString& p : {jpgPath, webpPath, tifPath}) {
      const CaptureRecord& r = model.recordAt(model.rowOf(p));
      QCOMPARE(r.captured, expectedPhoto);
      QCOMPARE(r.camera, QStringLiteral("Fujifilm X-T5"));
      QCOMPARE(r.lens, QStringLiteral("XF 23mm f/2"));
    }
    const CaptureRecord& mp4Rec = model.recordAt(model.rowOf(mp4Path));
    QCOMPARE(mp4Rec.captured,
             QDateTime::fromSecsSinceEpoch(1685620800LL, QTimeZone::utc()).toLocalTime());
    QCOMPARE(mp4Rec.camera, QStringLiteral("Apple iPhone 15"));
    const CaptureRecord& mkvRec = model.recordAt(model.rowOf(mkvPath));
    QCOMPARE(mkvRec.captured,
             QDateTime::fromSecsSinceEpoch(1640995200LL, QTimeZone::utc()).toLocalTime());

    // Oversized MP4 meta boxes (>256 KiB) must report unhandled so ffprobe runs.
    const QByteArray hugeMeta = box("meta", QByteArray(256 * 1024 + 16, '\0'));
    const QByteArray hugeDirect =
        box("ftyp", QByteArrayLiteral("isom\0\0\x02\0isom")) +
        box("moov", box("mvhd", mvhd) + hugeMeta);
    QVERIFY(!EmbeddedMetadata::parseVideoDetails(hugeDirect).handled);
    const QByteArray hugeUdta =
        box("ftyp", QByteArrayLiteral("isom\0\0\x02\0isom")) +
        box("moov", box("mvhd", mvhd) + box("udta", hugeMeta));
    QVERIFY(!EmbeddedMetadata::parseVideoDetails(hugeUdta).handled);

    // QuickTime MOV files with direct udta ©mak/©mod international-text atoms
    // (as written by ffmpeg and QuickTime) must preserve camera make and model.
    const auto qtUdtaText = [&](const char tag[4], const QByteArray& text) {
      QByteArray payload;
      const quint16 n = quint16(text.size());
      payload.append(char((n >> 8) & 0xFF));
      payload.append(char(n & 0xFF));
      payload.append('\x15'); // English language code (0x15C7)
      payload.append('\xC7');
      payload.append(text);
      return box(tag, payload);
    };
    const QByteArray qtMov =
        box("ftyp", QByteArrayLiteral("qt  \0\0\x02\0qt  ")) +
        box("moov", box("mvhd", mvhd) +
                        box("udta", qtUdtaText("\xA9""mak", "Canon") +
                                        qtUdtaText("\xA9""mod", "EOS R5")));
    const EmbeddedMetadata::VideoDetails qtDetails = EmbeddedMetadata::parseVideoDetails(qtMov);
    QVERIFY(qtDetails.handled);
    QCOMPARE(qtDetails.make, QStringLiteral("Canon"));
    QCOMPARE(qtDetails.model, QStringLiteral("EOS R5"));

    // Unix-epoch mvhd creation_time (< 1970 Mac offset) matches ffprobe.
    QByteArray unixMvhd(24, '\0');
    const quint32 unixTime = 1622541600U; // 2021-06-01T10:00:00Z
    unixMvhd[4] = char((unixTime >> 24) & 0xFF);
    unixMvhd[5] = char((unixTime >> 16) & 0xFF);
    unixMvhd[6] = char((unixTime >> 8) & 0xFF);
    unixMvhd[7] = char(unixTime & 0xFF);
    const QByteArray unixMp4 =
        box("ftyp", QByteArrayLiteral("isom\0\0\x02\0isom")) + box("moov", box("mvhd", unixMvhd));
    const EmbeddedMetadata::VideoDetails unixDetails = EmbeddedMetadata::parseVideoDetails(unixMp4);
    QVERIFY(unixDetails.handled);
    QCOMPARE(QDateTime::fromString(unixDetails.creationTime, Qt::ISODate).toSecsSinceEpoch(),
             qint64(unixTime));
  }

private:
  // Points settings and backups at a scratch profile for one test.
  [[nodiscard]] QScopeGuard<std::function<void()>> scratchProfile(const QTemporaryDir& dir) {
    const QByteArray oldData = qgetenv("XDG_DATA_HOME");
    qputenv("XDG_DATA_HOME", dir.filePath(QStringLiteral("data")).toUtf8());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.filePath(QStringLiteral("config")));
    return QScopeGuard<std::function<void()>>([this, oldData] {
      qputenv("XDG_DATA_HOME", oldData);
      QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                         m_scratch.filePath(QStringLiteral("config")));
    });
  }

  static QString settingsFile() {
    return QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("omaroll"),
                     QStringLiteral("omaroll")).fileName();
  }

  static void damage(const QString& ini, const QByteArray& bytes) {
    QFile file(ini);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(file.write(bytes), bytes.size());
  }

  QTemporaryDir m_scratch;
};

int main(int argc, char* argv[]) {
  disableHeadlessAudio();
  QGuiApplication application(argc, argv);
  if (argc == 3 && QByteArray(argv[1]) == "--ipc-peer") {
    SingleInstance instance(QString::fromLocal8Bit(argv[2]));
    const auto result = instance.claimOrNotify();
    if (result == SingleInstance::Result::Error) return 1;
    if (result == SingleInstance::Result::Forwarded) return 0;
    std::puts("primary");
    std::fflush(stdout);
    QTimer::singleShot(2000, &application, &QCoreApplication::quit);
    return application.exec();
  }
  OmarollTest test;
  QTEST_SET_MAIN_SOURCE_PATH
  return QTest::qExec(&test, argc, argv);
}
#include "tst_omaroll.moc"
