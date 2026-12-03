#include "sources/CaptureLocations.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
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

// [output] directory in Omasnap's config, with ~ and $HOME expanded. Lines
// starting with # or ; are comments, as Omasnap reads them.
QString omasnapDirectory() {
  QFile file(configHome() + QStringLiteral("/omasnap/omasnap.conf"));
  if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
  QTextStream stream(&file);
  bool output = false;
  while (!stream.atEnd()) {
    const QString line = stream.readLine().trimmed();
    if (line.isEmpty() || line.startsWith(QLatin1Char('#')) || line.startsWith(QLatin1Char(';'))) continue;
    if (line.startsWith(QLatin1Char('['))) {
      output = line == QStringLiteral("[output]");
      continue;
    }
    const qsizetype equals = line.indexOf(QLatin1Char('='));
    if (!output || equals < 0 || line.left(equals).trimmed() != QStringLiteral("directory")) continue;
    QString value = line.mid(equals + 1).trimmed();
    if (value.size() >= 2 && value.startsWith(QLatin1Char('"')) && value.endsWith(QLatin1Char('"')))
      value = value.mid(1, value.size() - 2);
    if (value.isEmpty()) return {};
    if (value == QStringLiteral("~") || value.startsWith(QStringLiteral("~/")))
      value.replace(0, 1, QDir::homePath());
    return normalizedUserDir(value);
  }
  return {};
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
