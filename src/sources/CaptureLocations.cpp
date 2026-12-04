#include "sources/CaptureLocations.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTextStream>

namespace {

QString normalizedUserDir(QString value) {
  if (value.startsWith(QStringLiteral("$HOME"))) {
    value.replace(0, 5, QDir::homePath());
  } else if (QDir::isRelativePath(value)) {
    value = QDir::homePath() + QLatin1Char('/') + value;
  }
  // xdg-user-dirs uses $HOME to mean "disabled". Scanning it recursively
  // would pull media from repositories, caches and unrelated applications.
  return QDir::cleanPath(value) == QDir::cleanPath(QDir::homePath()) ? QString() : value;
}

QString configHome() {
  const QString configured = qEnvironmentVariable("XDG_CONFIG_HOME");
  return configured.isEmpty() ? QDir::homePath() + QStringLiteral("/.config") : configured;
}

// XDG user dirs live in a shell-fragment file rather than anywhere Qt reads, and
// QStandardPaths does not honour a relocated XDG_PICTURES_DIR on every setup, so
// parse user-dirs.dirs directly. Values look like:
//   XDG_PICTURES_DIR="$HOME/Pictures"
QString xdgUserDir(const QString& key) {
  const QString configured = qEnvironmentVariable(key.toUtf8().constData());
  if (!configured.isEmpty()) {
    return normalizedUserDir(configured);
  }

  QFile file(configHome() + QStringLiteral("/user-dirs.dirs"));
  if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
    return {};
  }

  const QRegularExpression assignment(
      QStringLiteral(R"RX(^\s*%1\s*=\s*"([^"]*)"\s*$)RX").arg(QRegularExpression::escape(key)));

  QTextStream stream(&file);
  while (!stream.atEnd()) {
    const QRegularExpressionMatch match = assignment.match(stream.readLine());
    if (!match.hasMatch()) {
      continue;
    }
    return normalizedUserDir(match.captured(1));
  }
  return {};
}

// Resolve the first non-empty candidate, falling back to a directory under
// $HOME. Never returns empty, so callers can scan unconditionally.
QString resolve(const QString& override, const QString& xdgKey, const QString& fallbackLeaf) {
  const QString overridden = qEnvironmentVariable(override.toUtf8().constData());
  if (!overridden.isEmpty()) {
    return overridden;
  }
  const QString xdg = xdgUserDir(xdgKey);
  if (!xdg.isEmpty()) {
    return xdg;
  }
  return QDir::homePath() + QLatin1Char('/') + fallbackLeaf;
}

// [output] directory in Omasnap's config, read with QSettings as Omasnap
// reads it, so comments and quoting mean the same. ~ and $HOME expand, and a
// relative path is under home. An explicit home folder is kept: unlike an XDG
// user dir, it does not mean "disabled".
QString omasnapDirectory() {
  const QString path = configHome() + QStringLiteral("/omasnap/omasnap.conf");
  if (!QFileInfo(path).isFile()) return {};
  QString value = QSettings(path, QSettings::IniFormat).value(QStringLiteral("output/directory")).toString().trimmed();
  if (value.isEmpty()) return {};
  if (value == QStringLiteral("~") || value.startsWith(QStringLiteral("~/"))) {
    value.replace(0, 1, QDir::homePath());
  } else if (value.startsWith(QStringLiteral("$HOME"))) {
    value.replace(0, 5, QDir::homePath());
  } else if (QDir::isRelativePath(value)) {
    value = QDir::homePath() + QLatin1Char('/') + value;
  }
  return QDir::cleanPath(value);
}

} // namespace

namespace CaptureLocations {

QString screenshots() {
  for (const char* variable : {"OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR"}) {
    const QString overridden = qEnvironmentVariable(variable);
    if (!overridden.isEmpty()) return overridden;
  }
  const QString configured = omasnapDirectory();
  if (!configured.isEmpty()) return configured;
  // Omasnap's default. Older Omarchy saved screenshots straight into
  // Pictures, which the Pictures root covers either way.
  const QString screenshots = pictures() + QStringLiteral("/Screenshots");
  return QFileInfo(screenshots).isDir() ? screenshots : pictures();
}

QString recordings() {
  return resolve(QStringLiteral("OMARCHY_SCREENRECORD_DIR"), QStringLiteral("XDG_VIDEOS_DIR"),
                 QStringLiteral("Videos"));
}

QString pictures() {
  return resolve({}, QStringLiteral("XDG_PICTURES_DIR"), QStringLiteral("Pictures"));
}

QString videos() {
  return resolve({}, QStringLiteral("XDG_VIDEOS_DIR"), QStringLiteral("Videos"));
}

QString downloads() {
  return resolve({}, QStringLiteral("XDG_DOWNLOAD_DIR"), QStringLiteral("Downloads"));
}

QString ocrLanguages() {
  for (const char* variable : {"OMASNAP_OCR_LANGS", "OMARCHY_OCR_LANGS"}) {
    const QString configured = qEnvironmentVariable(variable).trimmed();
    if (!configured.isEmpty()) return configured;
  }
  return QStringLiteral("eng");
}

} // namespace CaptureLocations
