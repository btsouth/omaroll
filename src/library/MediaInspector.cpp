#include "library/MediaInspector.h"
#include "library/EmbeddedMetadata.h"
#include "library/MagickProbe.h"
#include "sources/CameraRaw.h"
#include "sources/CaptureScanner.h"

#include <QDateTime>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QtConcurrent>
#include <QTimer>

#include <cmath>

namespace {

constexpr int kInspectTimeoutMs = 5000;

QString present(QString value) {
  value = value.trimmed();
  return value.compare(QStringLiteral("undefined"), Qt::CaseInsensitive) == 0
             ? QString()
             : value;
}

double number(const QString& value, bool* okay = nullptr) {
  const QStringList parts = value.trimmed().split(QLatin1Char('/'));
  bool numeratorOkay = false;
  const double numerator = parts.value(0).toDouble(&numeratorOkay);
  bool denominatorOkay = true;
  const double denominator =
      parts.size() == 2 ? parts.at(1).toDouble(&denominatorOkay) : 1.0;
  const bool valid = numeratorOkay && denominatorOkay && denominator != 0;
  if (okay) {
    *okay = valid;
  }
  return valid ? numerator / denominator : 0;
}

QString compactNumber(double value, int precision = 1) {
  return QLocale::c().toString(value, 'f',
                               std::abs(value - std::round(value)) < 0.001 ? 0 : precision);
}

QString codecLabel(QString codec) {
  codec = codec.toLower();
  if (codec == QStringLiteral("h264")) {
    return QStringLiteral("H.264");
  }
  if (codec == QStringLiteral("hevc")) {
    return QStringLiteral("HEVC");
  }
  if (codec == QStringLiteral("av1")) {
    return QStringLiteral("AV1");
  }
  if (codec == QStringLiteral("vp9")) {
    return QStringLiteral("VP9");
  }
  if (codec == QStringLiteral("aac")) {
    return QStringLiteral("AAC");
  }
  if (codec == QStringLiteral("opus")) {
    return QStringLiteral("Opus");
  }
  return codec.toUpper();
}

// A track's language as the player names it: Qt reads the same ISO 639 tag
// and shows QLocale's name for it. Empty when untagged or undetermined.
QString trackLanguage(const QJsonObject& stream) {
  const QString code =
      stream.value(QStringLiteral("tags")).toObject().value(QStringLiteral("language")).toString().trimmed();
  if (code.isEmpty()) return {};
  const QLocale::Language language = QLocale::codeToLanguage(code, QLocale::AnyLanguageCode);
  if (language == QLocale::AnyLanguage || language == QLocale::C) return {};
  return QLocale::languageToString(language);
}

QString trackTitle(const QJsonObject& stream) {
  return stream.value(QStringLiteral("tags")).toObject().value(QStringLiteral("title")).toString().trimmed();
}

// An EXIF GPS degrees, minutes, seconds triple: "47/1, 36/1, 2232/100".
double degrees(const QString& value, bool* okay) {
  const QStringList parts = value.split(QLatin1Char(','), Qt::SkipEmptyParts);
  *okay = !parts.isEmpty() && parts.size() <= 3;
  double result = 0;
  double unit = 1;
  for (const QString& part : parts) {
    bool valid = false;
    result += number(part, &valid) / unit;
    *okay = *okay && valid;
    unit *= 60;
  }
  return result;
}

QString joined(const QStringList& parts) {
  QStringList kept;
  for (const QString& part : parts) {
    if (!part.isEmpty()) {
      kept.append(part);
    }
  }
  return kept.join(QStringLiteral("  ·  "));
}

} // namespace

MediaInspector::MediaInspector(QObject* parent) : QObject(parent) {}

MediaInspector::~MediaInspector() {
  if (m_process && m_process->state() != QProcess::NotRunning) {
    MagickProbe::stop(m_process);
    m_process->waitForFinished(1000);
  }
}

void MediaInspector::cancelCurrent() {
  if (!m_process) {
    return;
  }
  QProcess* previous = m_process;
  m_process = nullptr;
  disconnect(previous, nullptr, this, nullptr);
  MagickProbe::stop(previous);
  connect(previous, &QProcess::finished, previous, &QObject::deleteLater);
  if (previous->state() == QProcess::NotRunning) {
    previous->deleteLater();
  }
}

void MediaInspector::setLoading(bool loading) {
  if (m_loading == loading) {
    return;
  }
  m_loading = loading;
  emit loadingChanged();
}

void MediaInspector::inspect(const QString& path, bool video) {
  ++m_generation;
  cancelCurrent();

  const bool changed = m_path != path || !m_lines.isEmpty() || !m_coordinates.isEmpty();
  m_path = path;
  m_lines.clear();
  m_coordinates.clear();
  if (changed) {
    emit detailsChanged();
  }

  if (path.isEmpty() || !QFileInfo(path).isFile()) {
    setLoading(false);
    return;
  }

  // Keywords, rating and description from the file and its sidecar, read
  // again on every open, so a sidecar edited in place shows without a rescan.
  if (m_readEmbedded && !CaptureScanner::isDocument(QFileInfo(path).suffix())) {
    const quint64 generation = m_generation;
    QtConcurrent::run([path] { return EmbeddedMetadata::read(path, EmbeddedMetadata::findSidecar(path)); })
        .then(this, [this, generation, path](const EmbeddedMetadata::Fields& fields) {
          if (generation != m_generation) return;
          emit embeddedRead(path, fields.keywords, fields.rating, fields.description);
        });
  }

  if (!video && CameraRaw::isRawFile(path)) {
    // Header reads, on a worker so a slow disk cannot stall the window.
    const quint64 generation = m_generation;
    setLoading(true);
    QtConcurrent::run([path] { return describeRaw(path); })
        .then(this, [this, generation](const QStringList& lines) {
          if (generation != m_generation) return;
          m_lines = lines;
          emit detailsChanged();
          setLoading(false);
        });
    return;
  }

  const QString program = QStandardPaths::findExecutable(
      video ? QStringLiteral("ffprobe") : QStringLiteral("magick"));
  if (program.isEmpty()) {
    setLoading(false);
    return;
  }

  const QString suffix = CaptureScanner::mediaSuffix(path);
  setLoading(true);
  if (video) {
    startProcess(program, path, true, suffix, {});
    return;
  }
  // ImageMagick is told which coder reads the file, so it never picks one
  // from the contents. Finding it reads the file's first bytes, on a worker.
  const quint64 generation = m_generation;
  QtConcurrent::run([path, suffix] { return MagickProbe::coderFor(path, suffix); })
      .then(this, [this, generation, program, path, suffix](const QString& coder) {
        if (generation != m_generation) return;
        if (!coder.isEmpty()) {
          startProcess(program, path, false, suffix, coder);
          return;
        }
        // A vector picture is not handed to ImageMagick; its format is its name.
        if (suffix == u"svg" || suffix == u"svgz") {
          m_lines = {QStringLiteral("SVG")};
          emit detailsChanged();
        }
        setLoading(false);
      });
}

void MediaInspector::startProcess(const QString& program, const QString& path, bool video,
                                  const QString& suffix, const QString& coder) {
  auto* process = new QProcess(this);
  m_process = process;
  const quint64 generation = m_generation;
  process->setProcessChannelMode(QProcess::SeparateChannels);
  // Its own session, so the timeout also stops anything the tool started.
  MagickProbe::isolate(process);

  connect(process, &QProcess::finished, this,
          [this, process, generation, video, suffix](int exitCode,
                                                     QProcess::ExitStatus status) {
            const bool current = m_process == process && generation == m_generation;
            if (current) {
              m_process = nullptr;
              if (status == QProcess::NormalExit && exitCode == 0) {
                const QByteArray output = process->readAllStandardOutput();
                m_lines = video ? parseVideo(output, suffix) : parseImage(output);
                m_coordinates = video ? videoCoordinates(output) : imageCoordinates(output);
                emit detailsChanged();
              }
              setLoading(false);
            }
            process->deleteLater();
          });
  connect(process, &QProcess::errorOccurred, this,
          [this, process, generation](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart && m_process == process &&
                generation == m_generation) {
              m_process = nullptr;
              setLoading(false);
              process->deleteLater();
            }
          });

  if (video) {
    process->start(program,
                   {QStringLiteral("-v"), QStringLiteral("error"),
                    QStringLiteral("-show_entries"),
                    QStringLiteral("format=format_name,bit_rate:format_tags=location,"
                                   "com.apple.quicktime.location.ISO6709:stream="
                                   "codec_type,codec_name,profile,pix_fmt,"
                                   "r_frame_rate,bit_rate,sample_rate,channel_layout,"
                                   "color_transfer,color_primaries:stream_tags=language,title:"
                                   "stream_side_data"),
                    QStringLiteral("-of"), QStringLiteral("json"), path});
  } else {
    // Fixed fields and fixed order make this independent of locale and of the
    // filename. Missing EXIF properties are empty lines under -quiet.
    const QString format = QStringLiteral(
        "%m\n%[EXIF:DateTimeOriginal]\n%[EXIF:DateTimeDigitized]\n"
        "%[EXIF:Make]\n%[EXIF:Model]\n%[EXIF:LensModel]\n"
        "%[EXIF:FNumber]\n%[EXIF:ExposureTime]\n%[EXIF:ISOSpeedRatings]\n"
        "%[EXIF:FocalLength]\n%z\n%[colorspace]\n"
        "%[EXIF:GPSLatitude]\n%[EXIF:GPSLatitudeRef]\n%[EXIF:GPSLongitude]\n%[EXIF:GPSLongitudeRef]\n");
    process->start(program, {QStringLiteral("identify"), QStringLiteral("-ping"),
                             QStringLiteral("-quiet"),
                             QStringLiteral("-format"), format,
                             MagickProbe::argument(coder, path)});
  }
  QTimer::singleShot(kInspectTimeoutMs, process, [process] { MagickProbe::stop(process); });
}

QStringList MediaInspector::parseImage(const QByteArray& output) {
  const QStringList fields =
      QString::fromUtf8(output).split(QLatin1Char('\n'), Qt::KeepEmptyParts);
  if (fields.isEmpty()) {
    return {};
  }

  QStringList lines;
  const QString format = present(fields.value(0)).toUpper();
  const QString depth = present(fields.value(10));
  const QString colorSpace = present(fields.value(11));
  const QString formatLine = joined(
      {format, colorSpace, depth.isEmpty() ? QString() : depth + QStringLiteral("-bit")});
  if (!formatLine.isEmpty()) {
    lines.append(formatLine);
  }

  QString taken = present(fields.value(1));
  if (taken.isEmpty()) {
    taken = present(fields.value(2));
  }
  const QDateTime date =
      QDateTime::fromString(taken, QStringLiteral("yyyy:MM:dd HH:mm:ss"));
  if (date.isValid()) {
    lines.append(QStringLiteral("Taken  ·  ") + dateLabel(date));
  }

  const QString make = present(fields.value(3));
  const QString model = present(fields.value(4));
  QString camera = model;
  if (!make.isEmpty() && !model.startsWith(make, Qt::CaseInsensitive)) {
    camera = make + QLatin1Char(' ') + model;
  } else if (camera.isEmpty()) {
    camera = make;
  }
  if (!camera.isEmpty()) {
    lines.append(QStringLiteral("Camera  ·  ") + camera.simplified());
  }

  const QString lens = present(fields.value(5));
  if (!lens.isEmpty()) {
    lines.append(QStringLiteral("Lens  ·  ") + lens);
  }

  QStringList exposure;
  bool okay = false;
  const double aperture = number(present(fields.value(6)), &okay);
  if (okay && aperture > 0) {
    exposure.append(QStringLiteral("f/") + compactNumber(aperture));
  }
  const QString exposureTime = present(fields.value(7));
  if (!exposureTime.isEmpty()) {
    exposure.append(exposureTime + QStringLiteral(" s"));
  }
  const QString iso = present(fields.value(8));
  if (!iso.isEmpty()) {
    exposure.append(QStringLiteral("ISO ") + iso);
  }
  const double focalLength = number(present(fields.value(9)), &okay);
  if (okay && focalLength > 0) {
    exposure.append(compactNumber(focalLength) + QStringLiteral(" mm"));
  }
  if (!exposure.isEmpty()) {
    lines.append(exposure.join(QStringLiteral("  ·  ")));
  }
  const QString location = imageCoordinates(output);
  if (!location.isEmpty()) {
    lines.append(QStringLiteral("Location  ·  ") + location);
  }
  return lines;
}

QString MediaInspector::coordinateText(double latitude, double longitude) {
  if (!std::isfinite(latitude) || !std::isfinite(longitude) || std::abs(latitude) > 90 ||
      std::abs(longitude) > 180) {
    return {};
  }
  const auto text = [](double value) {
    QString result = QLocale::c().toString(value, 'f', 6);
    while (result.endsWith(QLatin1Char('0'))) result.chop(1);
    if (result.endsWith(QLatin1Char('.'))) result.chop(1);
    return result == QStringLiteral("-0") ? QStringLiteral("0") : result;
  };
  return text(latitude) + QStringLiteral(", ") + text(longitude);
}

QString MediaInspector::imageCoordinates(const QByteArray& output) {
  const QStringList fields =
      QString::fromUtf8(output).split(QLatin1Char('\n'), Qt::KeepEmptyParts);
  bool latitudeOkay = false;
  bool longitudeOkay = false;
  double latitude = degrees(present(fields.value(12)), &latitudeOkay);
  double longitude = degrees(present(fields.value(14)), &longitudeOkay);
  if (!latitudeOkay || !longitudeOkay) return {};
  // A camera with no fix may still write zeroes.
  if (latitude == 0 && longitude == 0) return {};
  if (present(fields.value(13)).startsWith(QLatin1Char('S'), Qt::CaseInsensitive)) latitude = -latitude;
  if (present(fields.value(15)).startsWith(QLatin1Char('W'), Qt::CaseInsensitive)) longitude = -longitude;
  return coordinateText(latitude, longitude);
}

QString MediaInspector::videoCoordinates(const QByteArray& output) {
  const QJsonObject tags = QJsonDocument::fromJson(output)
                               .object()
                               .value(QStringLiteral("format"))
                               .toObject()
                               .value(QStringLiteral("tags"))
                               .toObject();
  QString location = tags.value(QStringLiteral("location")).toString();
  if (location.isEmpty()) location = tags.value(QStringLiteral("com.apple.quicktime.location.ISO6709")).toString();
  // ISO 6709, as phones write it: "+47.6062-122.3321+012.3/".
  static const QRegularExpression iso6709(
      QStringLiteral("^([+-]\\d+(?:\\.\\d+)?)([+-]\\d+(?:\\.\\d+)?)"));
  const QRegularExpressionMatch match = iso6709.match(location.trimmed());
  if (!match.hasMatch()) return {};
  const double latitude = match.captured(1).toDouble();
  const double longitude = match.captured(2).toDouble();
  if (latitude == 0 && longitude == 0) return {};
  return coordinateText(latitude, longitude);
}

QString MediaInspector::dateLabel(const QDateTime& when) {
  const QLocale locale = QLocale::system();
  return locale.toString(when.date(), QStringLiteral("d MMMM yyyy")) + QStringLiteral("  ·  ") +
         locale.toString(when.time(), QLocale::ShortFormat);
}

QStringList MediaInspector::describeRaw(const QString& path) {
  const CameraRaw::Metadata metadata = CameraRaw::readMetadata(path);
  const auto positive = [](double value) {
    return value > 0 ? QLocale::c().toString(value, 'g', 6) : QString();
  };
  // The fields parseImage() reads from ImageMagick, in its order.
  const QStringList fields = {
      CaptureScanner::mediaSuffix(path),
      metadata.taken.toString(QStringLiteral("yyyy:MM:dd HH:mm:ss")),
      QString(),
      metadata.make,
      metadata.model,
      metadata.lens,
      positive(metadata.fNumber),
      metadata.exposureTime,
      metadata.iso > 0 ? QString::number(metadata.iso) : QString(),
      positive(metadata.focalLength),
      QString(),
      QString(),
  };
  return parseImage(fields.join(QLatin1Char('\n')).toUtf8());
}

QStringList MediaInspector::parseVideo(const QByteArray& output, const QString& suffix) {
  QJsonParseError error;
  const QJsonDocument document = QJsonDocument::fromJson(output, &error);
  if (error.error != QJsonParseError::NoError || !document.isObject()) {
    return {};
  }

  const QJsonObject root = document.object();
  const QJsonObject format = root.value(QStringLiteral("format")).toObject();
  QJsonObject video;
  QList<QJsonObject> audios;
  QList<QJsonObject> subtitles;
  for (const QJsonValue& value : root.value(QStringLiteral("streams")).toArray()) {
    const QJsonObject stream = value.toObject();
    const QString type = stream.value(QStringLiteral("codec_type")).toString();
    if (type == QStringLiteral("video") && video.isEmpty()) {
      video = stream;
    } else if (type == QStringLiteral("audio")) {
      audios.append(stream);
    } else if (type == QStringLiteral("subtitle")) {
      subtitles.append(stream);
    }
  }

  QStringList lines;
  const QString container = suffix.isEmpty()
                                ? format.value(QStringLiteral("format_name")).toString()
                                      .section(QLatin1Char(','), 0, 0).toUpper()
                                : suffix.toUpper();
  const QString codec =
      codecLabel(video.value(QStringLiteral("codec_name")).toString());
  const QString profile = present(video.value(QStringLiteral("profile")).toString());
  const QString pixels = present(video.value(QStringLiteral("pix_fmt")).toString());
  const QString videoLine = joined({container, codec, profile, pixels});
  if (!videoLine.isEmpty()) {
    lines.append(videoLine);
  }

  const QString transfer = video.value(QStringLiteral("color_transfer")).toString();
  const QString primaries = video.value(QStringLiteral("color_primaries")).toString();
  QString hdr;
  if (transfer == QStringLiteral("smpte2084")) {
    hdr = primaries == QStringLiteral("bt2020") ? QStringLiteral("HDR10 (PQ)") : QStringLiteral("HDR (PQ)");
  } else if (transfer == QStringLiteral("arib-std-b67")) {
    hdr = QStringLiteral("HLG");
  }
  for (const auto& value : video.value(QStringLiteral("side_data_list")).toArray()) {
    if (value.toObject().value(QStringLiteral("side_data_type")).toString().contains(QStringLiteral("DOVI"))) {
      hdr = QStringLiteral("Dolby Vision");
    }
  }
  if (!hdr.isEmpty()) lines.append(hdr);

  QStringList rate;
  bool okay = false;
  const double frames =
      number(video.value(QStringLiteral("r_frame_rate")).toString(), &okay);
  if (okay && frames > 0) {
    rate.append(compactNumber(frames, 2) + QStringLiteral(" fps"));
  }
  QString bitRate = format.value(QStringLiteral("bit_rate")).toString();
  if (bitRate.isEmpty()) {
    bitRate = video.value(QStringLiteral("bit_rate")).toString();
  }
  const double bits = bitRate.toDouble(&okay);
  if (okay && bits > 0) {
    rate.append(compactNumber(bits / 1'000'000.0) + QStringLiteral(" Mbps"));
  }
  if (!rate.isEmpty()) {
    lines.append(rate.join(QStringLiteral("  ·  ")));
  }

  // Every audio track, named as the player's track switch names it: its
  // title, else its language. Several are numbered in the player's order.
  for (qsizetype i = 0; i < audios.size(); ++i) {
    const QJsonObject& audio = audios.at(i);
    QString sampleRate;
    const double samples =
        audio.value(QStringLiteral("sample_rate")).toString().toDouble(&okay);
    if (okay && samples > 0) {
      sampleRate = compactNumber(samples / 1000.0) + QStringLiteral(" kHz");
    }
    const QString title = trackTitle(audio);
    const QString audioLine = joined(
        {audios.size() > 1 ? QStringLiteral("Audio %1").arg(i + 1) : QString(),
         title.isEmpty() ? trackLanguage(audio) : title,
         codecLabel(audio.value(QStringLiteral("codec_name")).toString()),
         present(audio.value(QStringLiteral("channel_layout")).toString()), sampleRate});
    if (!audioLine.isEmpty()) {
      lines.append(audioLine);
    }
  }
  // The embedded subtitles, as the subtitle switch lists them: the language,
  // else the track's number.
  if (!subtitles.isEmpty()) {
    QStringList names;
    for (qsizetype i = 0; i < subtitles.size(); ++i) {
      const QString language = trackLanguage(subtitles.at(i));
      names.append(language.isEmpty() ? QStringLiteral("Track %1").arg(i + 1) : language);
    }
    lines.append(QStringLiteral("Subtitles  ·  ") + names.join(QStringLiteral(", ")));
  }
  const QString location = videoCoordinates(output);
  if (!location.isEmpty()) {
    lines.append(QStringLiteral("Location  ·  ") + location);
  }
  return lines;
}
