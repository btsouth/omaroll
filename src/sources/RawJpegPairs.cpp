#include "sources/RawJpegPairs.h"

#include "sources/CameraRaw.h"

#include <QFileInfo>
#include <QSet>

#include <algorithm>

namespace RawJpegPairs {
Companions find(const QStringList& paths) {
  struct Candidates {
    QString raw;
    QString jpeg;
    int raws = 0;
    int jpegs = 0;
  };
  QHash<QString, Candidates> candidates;
  QSet<QString> seen;
  seen.reserve(paths.size());
  for (const QString& path : paths) {
    if (seen.contains(path)) continue;
    seen.insert(path);
    const qsizetype slash = path.lastIndexOf(QLatin1Char('/'));
    const qsizetype dot = path.lastIndexOf(QLatin1Char('.'));
    if (dot <= slash || dot + 1 >= path.size()) continue;
    const QString suffix = path.mid(dot + 1).toLower();
    const bool raw = CameraRaw::isRaw(suffix);
    if (!raw && suffix != u"jpg" && suffix != u"jpeg") continue;
    QString dir;
    if (path.startsWith(QLatin1Char('/'))) {
      dir = slash == 0 ? QStringLiteral("/") : path.left(slash);
    } else {
      dir = QFileInfo(path).absolutePath();
    }
    const QString base = path.mid(slash + 1, dot - slash - 1).toCaseFolded();
    const QString key = dir + QLatin1Char('/') + base;
    Candidates& group = candidates[key];
    if (raw) {
      group.raw = path;
      ++group.raws;
    } else {
      group.jpeg = path;
      ++group.jpegs;
    }
  }
  Companions result;
  for (const Candidates& group : candidates) {
    if (group.raws == 1 && group.jpegs == 1) {
      result.insert(group.raw, group.jpeg);
      result.insert(group.jpeg, group.raw);
    }
  }
  return result;
}

void assign(QList<CaptureRecord>& records) {
  if (std::none_of(records.cbegin(), records.cend(),
                   [](const CaptureRecord& record) { return record.raw; })) {
    for (CaptureRecord& record : records) record.companionPath.clear();
    return;
  }
  QStringList paths;
  paths.reserve(records.size());
  for (const CaptureRecord& record : records) paths.append(record.path);
  const Companions companions = find(paths);
  for (CaptureRecord& record : records) record.companionPath = companions.value(record.path);
}

QStringList grouped(const QStringList& paths, const Companions& companions, const QString& preferred) {
  QStringList result;
  QSet<QString> seen;
  const QSet<QString> available(paths.begin(), paths.end());
  result.reserve(paths.size());
  for (const QString& path : paths) {
    if (seen.contains(path)) continue;
    const QString companion = companions.value(path);
    if (companion.isEmpty() || !available.contains(companion)) {
      result.append(path);
      seen.insert(path);
      continue;
    }
    const QString representative = (path == preferred || companion == preferred)
                                       ? preferred
                                       : (CameraRaw::isRawFile(path) ? path : companion);
    result.append(representative);
    seen.insert(path);
    seen.insert(companion);
  }
  return result;
}
} // namespace RawJpegPairs
