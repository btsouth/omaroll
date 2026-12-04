#include "app/AppSettings.h"
#include "library/CaptureFilterModel.h"
#include "library/CaptureModel.h"
#include "library/MediaMetadataIndex.h"
#include "sources/CaptureScanner.h"
#include "thumbs/ThumbnailCache.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSettings>
#include <QSet>
#include <QTemporaryDir>
#include <QTextStream>
#include <QTimer>

#include <sys/resource.h>
#include <time.h>

// Optional benchmark, not a timing assertion in CI. Each invocation owns its
// settings, cache and generated files. Fixture creation is outside the timers.
int main(int argc, char** argv) {
  QCoreApplication application(argc, argv);
  const bool existingLibrary = application.arguments().value(1) == QStringLiteral("--library");
  int count = existingLibrary ? 0 : application.arguments().value(1).toInt();
  if ((!existingLibrary && (count < 100 || count > 100000)) ||
      (existingLibrary && !QFileInfo(application.arguments().value(2)).isDir())) {
    QTextStream(stderr) << "Usage: omaroll_benchmark_library <100..100000> | --library <directory>\n";
    return 2;
  }
  QTemporaryDir scratch;
  if (!scratch.isValid()) {
    return 1;
  }
  const QString pictures = existingLibrary
      ? QFileInfo(application.arguments().value(2)).canonicalFilePath()
      : scratch.filePath(QStringLiteral("Pictures"));
  const QString empty = scratch.filePath(QStringLiteral("empty"));
  QDir().mkpath(pictures);
  QDir().mkpath(empty);
  qputenv("XDG_CACHE_HOME", scratch.filePath(QStringLiteral("cache")).toUtf8());
  qputenv("XDG_DATA_HOME", scratch.filePath(QStringLiteral("data")).toUtf8());
  for (const char* name : {"XDG_PICTURES_DIR", "XDG_VIDEOS_DIR", "XDG_DOWNLOAD_DIR",
                           "OMASNAP_SCREENSHOT_DIR", "OMARCHY_SCREENSHOT_DIR", "OMARCHY_SCREENRECORD_DIR"}) {
    qputenv(name, empty.toUtf8());
  }
  QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                     scratch.filePath(QStringLiteral("config")));
  QStringList files;
  if (!existingLibrary) {
    QImage image(1000, 750, QImage::Format_RGB32);
    image.fill(Qt::green);
    const QString seed = scratch.filePath(QStringLiteral("seed.png"));
    if (!image.save(seed)) {
      return 1;
    }
    QFile seedFile(seed);
    if (!seedFile.open(QIODevice::ReadOnly)) {
      return 1;
    }
    const QByteArray bytes = seedFile.readAll();
    for (int index = 0; index < count; ++index) {
      const QString folder = pictures + QStringLiteral("/folder%1").arg(index / 500);
      if (index % 500 == 0 && !QDir().mkpath(folder)) {
        return 1;
      }
      const QString path = folder + QStringLiteral("/image%1.png").arg(index);
      QFile file(path);
      if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) {
        return 1;
      }
      files.append(path);
    }
  } else {
    const auto records = CaptureScanner::scan({{pictures, 4}});
    count = records.size();
    for (const auto& record : records) files.append(record.path);
    if (count < 20) {
      QTextStream(stderr) << "The library must contain at least 20 supported media files\n";
      return 2;
    }
  }
  QJsonObject result{{QStringLiteral("files"), count},
                     {QStringLiteral("fixture_mode"), existingLibrary ? QStringLiteral("existing-library")
                                                                     : QStringLiteral("generated-png")},
                     {QStringLiteral("qt"), QString::fromLatin1(qVersion())},
                     {QStringLiteral("cache_budget_bytes"), ThumbnailCache::kMaxCacheBytes}};
  if (application.arguments().contains(QStringLiteral("--metadata"))) {
    AppSettings settings;
    if (!settings.addLibraryFolder(QUrl::fromLocalFile(pictures))) return 1;
    CaptureModel model(&settings);
    CaptureFilterModel proxy;
    proxy.setSourceModel(&model);
    // Separate loops, so the scan's timeout cannot end the indexing wait.
    QEventLoop scan;
    QObject::connect(&model, &CaptureModel::scanningChanged, &scan, [&] {
      if (!model.scanning()) scan.quit();
    });
    QTimer::singleShot(30000, &scan, &QEventLoop::quit);
    scan.exec();
    if (model.scanning() || model.rowCount() != count) {
      QTextStream(stderr) << "Scan did not settle: " << model.rowCount() << " of " << count << "\n";
      return 1;
    }
    QCoreApplication::processEvents();
    QEventLoop loop;
    int notifications = 0;
    int pairingNotifications = 0;
    double firstMs = 0;
    QElapsedTimer elapsed; elapsed.start();
    const auto cpuMs = [] {
      timespec now {};
      clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
      return now.tv_sec * 1000.0 + now.tv_nsec / 1e6;
    };
    const double cpuStart = cpuMs();
    QObject::connect(&model, &QAbstractItemModel::dataChanged, &loop, [&] {
      ++notifications;
      if (firstMs == 0) firstMs = elapsed.nsecsElapsed() / 1e6;
    });
    QObject::connect(&proxy, &QAbstractItemModel::dataChanged, &loop,
        [&](const QModelIndex&, const QModelIndex&, const QList<int>& roles) {
          if (roles.contains(CaptureModel::CompanionPathRole)) ++pairingNotifications;
        });
    MediaMetadataIndex metadata(&model);
    QObject::connect(&metadata, &MediaMetadataIndex::indexingChanged, &loop, [&] {
      if (!metadata.indexing()) QTimer::singleShot(0, &loop, &QEventLoop::quit);
    });
    QTimer::singleShot(600000, &loop, &QEventLoop::quit);
    loop.exec();
    QCoreApplication::processEvents();
    if (metadata.indexing() || metadata.completed() != metadata.total()) {
      QTextStream(stderr) << "Indexing did not settle: " << metadata.completed() << " of "
                          << metadata.total() << (metadata.indexing() ? ", still indexing" : "")
                          << " after " << elapsed.elapsed() << " ms\n";
      return 1;
    }
    result.insert(QStringLiteral("metadata_total"), metadata.total());
    result.insert(QStringLiteral("metadata_notifications"), notifications);
    result.insert(QStringLiteral("pairing_notifications"), pairingNotifications);
    result.insert(QStringLiteral("first_metadata_ms"), firstMs);
    result.insert(QStringLiteral("indexing_wall_ms"), elapsed.nsecsElapsed() / 1e6);
    result.insert(QStringLiteral("indexing_gui_cpu_ms"), cpuMs() - cpuStart);
    QTextStream(stdout) << QJsonDocument(result).toJson();
    return 0;
  }
  QJsonArray scans;
  QElapsedTimer timer;
  for (int run = 0; run < 5; ++run) {
    timer.start();
    const auto records = CaptureScanner::scan({{pictures, 4}});
    scans.append(timer.nsecsElapsed() / 1e6);
    if (records.size() != count) {
      return 1;
    }
  }
  result.insert(QStringLiteral("scan_ms"), scans);
  AppSettings settings;
  if (!settings.addLibraryFolder(QUrl::fromLocalFile(pictures))) {
    return 1;
  }
  timer.start();
  CaptureModel model(&settings);
  CaptureFilterModel proxy;
  proxy.setSourceModel(&model);
  QEventLoop wait;
  QTimer timeout;
  timeout.setSingleShot(true);
  QObject::connect(&timeout, &QTimer::timeout, &wait, &QEventLoop::quit);
  QObject::connect(&model, &CaptureModel::scanningChanged, &wait, [&] {
    if (!model.scanning()) {
      wait.quit();
    }
  });
  timeout.start(60000);
  wait.exec();
  if (model.scanning() || proxy.rowCount() != count) {
    return 1;
  }
  result.insert(QStringLiteral("model_and_proxy_ms"), timer.nsecsElapsed() / 1e6);
  timer.restart();
  proxy.setSortMode(CaptureFilterModel::NameAscending);
  if (proxy.rowCount() != count || proxy.pathAt(0).isEmpty()) {
    return 1;
  }
  result.insert(QStringLiteral("natural_sort_ms"), timer.nsecsElapsed() / 1e6);
  timer.restart();
  proxy.setSearchText(QStringLiteral("000"));
  const int matches = proxy.rowCount();
  result.insert(QStringLiteral("filename_filter_ms"), timer.nsecsElapsed() / 1e6);
  result.insert(QStringLiteral("filename_filter_matches"), matches);
  timer.restart();
  proxy.setSearchText({});
  if (proxy.rowCount() != count) return 1;
  result.insert(QStringLiteral("clear_filename_filter_ms"), timer.nsecsElapsed() / 1e6);
  const int membershipArgument = application.arguments().indexOf(QStringLiteral("--memberships"));
  const int memberships = membershipArgument < 0 ? 0
      : qBound(0, application.arguments().value(membershipArgument + 1).toInt(), count);
  if (memberships > 0) {
    const QString collection = QStringLiteral("Benchmark");
    const QStringList members = files.last(memberships);
    if (!settings.createAlbum(collection) || !settings.addToAlbum(collection, members) ||
        !settings.createTag(collection) || !settings.addTag(collection, members)) return 1;
    const auto records = CaptureScanner::scan({{pictures, 4}});
    QJsonArray reconciliation;
    for (int run = 0; run < 3; ++run) {
      timer.restart();
      settings.reconcileAlbums(records);
      settings.reconcileTags(records);
      reconciliation.append(timer.nsecsElapsed() / 1e6);
      if (settings.albumPaths(collection).size() != memberships ||
          settings.tagPaths(collection).size() != memberships) return 1;
    }
    result.insert(QStringLiteral("memberships_per_collection"), memberships);
    result.insert(QStringLiteral("album_and_tag_reconciliation_ms"), reconciliation);
  }
  QJsonArray thumbnails;
  QStringList thumbnailFiles;
  QSet<QString> sampled;
  QMap<QString, QStringList> byFormat;
  // Generated hardlinks encode seed identity in their names. Spread the cold
  // sample across seeds instead of taking one mtime group twenty times.
  for (const QString& path : files) {
    const QString name = QFileInfo(path).fileName();
    const int marker = name.indexOf(QStringLiteral("-seed-"));
    const QString identity = marker < 0 ? path : name.mid(marker);
    if (sampled.contains(identity)) continue;
    sampled.insert(identity);
    byFormat[CaptureScanner::mediaSuffix(path)].append(path);
  }
  while (thumbnailFiles.size() < 20) {
    bool added = false;
    for (auto& paths : byFormat) {
      if (paths.isEmpty()) continue;
      thumbnailFiles.append(paths.takeFirst());
      added = true;
      if (thumbnailFiles.size() == 20) break;
    }
    if (!added) break;
  }
  if (thumbnailFiles.size() < 20) {
    QTextStream(stderr) << "Need at least 20 distinct media seeds for the thumbnail sample\n";
    return 2;
  }
  result.insert(QStringLiteral("thumbnail_sample"), QJsonArray::fromStringList(thumbnailFiles));
  for (int run = 0; run < 2; ++run) {
    timer.restart();
    for (int index = 0; index < 20; ++index) {
      if (ThumbnailCache::thumbnail(thumbnailFiles[index], QSize(320, 240), 1).isNull()) {
        return 1;
      }
    }
    thumbnails.append(timer.nsecsElapsed() / 1e6);
  }
  result.insert(QStringLiteral("twenty_thumbnails_cold_warm_ms"), thumbnails);
  struct rusage usage{};
  if (getrusage(RUSAGE_SELF, &usage) != 0) {
    return 1;
  }
  result.insert(QStringLiteral("benchmark_peak_rss_kib"), static_cast<qint64>(usage.ru_maxrss));
  QTextStream(stdout) << QJsonDocument(result).toJson(QJsonDocument::Indented);
  return 0;
}
