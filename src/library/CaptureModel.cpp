#include "library/CaptureModel.h"
#include "app/StartupTrace.h"

#include "actions/FileDrag.h"

#include "app/AppSettings.h"
#include "library/CaptureRoles.h"
#include "sources/CameraRaw.h"
#include "sources/CaptureLocations.h"
#include "sources/FileVersion.h"
#include "sources/DecodeJournal.h"
#include "sources/ImageBudget.h"
#include "sources/PinnedImageReader.h"

#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QLocale>
#include <QtConcurrent/QtConcurrentRun>

#include <utility>

namespace {

QString kindLabel(CaptureRecord::Kind kind) {
  switch (kind) {
  case CaptureRecord::Screenshot:
    return QStringLiteral("Screenshot");
  case CaptureRecord::Recording:
    return QStringLiteral("Recording");
  case CaptureRecord::Picture:
    return QStringLiteral("Picture");
  case CaptureRecord::Video:
    return QStringLiteral("Video");
  case CaptureRecord::Download:
    return QStringLiteral("Download");
  case CaptureRecord::Document:
    return QStringLiteral("PDF document");
  }
  return {};
}

QString sizeLabel(qint64 bytes) {
  return QLocale::system().formattedDataSize(bytes, 1, QLocale::DataSizeTraditionalFormat);
}

QString rawFormatFor(const CaptureRecord& record) {
  if (!record.isRaw()) {
    return {};
  }
  const qsizetype slash = record.path.lastIndexOf(QLatin1Char('/'));
  const qsizetype dot = record.path.lastIndexOf(QLatin1Char('.'));
  if (dot <= slash || dot + 1 >= record.path.size()) {
    return {};
  }
  return record.path.mid(dot + 1).toUpper();
}

// A rescan storm at the end of a recording (the processed file moved over the
// original, a preview written and removed) all lands inside this window.
constexpr int kRefreshDebounceMs = 600;
constexpr int kFallbackRefreshMs = 60'000;
// A few removal runs preserve the view more smoothly as a normal model diff.
// Hundreds of interleaved runs make QList shift and proxy updates quadratic,
// as when a large mounted library disappears or half a generated tree is
// removed. One reset is bounded and lets the grid restore its place by path.
constexpr int kMaximumIncrementalRemovalRuns = 256;

} // namespace

CaptureModel::CaptureModel(AppSettings* settings, QObject* parent)
    : QAbstractListModel(parent), m_settings(settings),
      m_cancel(std::make_shared<std::atomic_bool>(false)), m_labelDate(QDate::currentDate()) {
  m_refreshTimer.setSingleShot(true);
  m_refreshTimer.setInterval(kRefreshDebounceMs);
  connect(&m_refreshTimer, &QTimer::timeout, this, &CaptureModel::refresh);

  m_fallbackRefreshTimer.setInterval(kFallbackRefreshMs);
  connect(&m_fallbackRefreshTimer, &QTimer::timeout, this, &CaptureModel::scheduleRefresh);

  connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] { scheduleRefresh(); });

  connect(&m_scanWatcher, &QFutureWatcher<ScanResult>::finished, this, [this] {
    if (!m_cancel->load()) {
      adoptResults(m_scanWatcher.future().takeResult());
    }
  });

  if (m_settings) {
    // A source setting change means the roots moved; rescan rather than filter.
    connect(m_settings, &AppSettings::scanDownloadsChanged, this, &CaptureModel::refresh);
    connect(m_settings, &AppSettings::scanDownloadsChanged, this,
            &CaptureModel::automaticFoldersChanged);
    connect(m_settings, &AppSettings::recursionDepthChanged, this, &CaptureModel::refresh);
    connect(m_settings, &AppSettings::libraryFoldersChanged, this, [this] {
      rewatch();
      refresh();
    });
    // A mark change only repaints flags, so never pay for a rescan.
    connect(m_settings, &AppSettings::marksChanged, this, &CaptureModel::applyMarks);
  }

  m_midnightTimer.setSingleShot(true);
  connect(&m_midnightTimer, &QTimer::timeout, this, [this] {
    checkDayRollover();
    scheduleMidnight();
  });
  scheduleMidnight();

  rewatch();
  refresh();
}

CaptureModel::~CaptureModel() {
  // Stop the walk rather than wait for a large tree to finish; the result is
  // discarded either way, and the wait keeps the future from delivering into
  // a destroyed watcher.
  requestStop();
  m_scanWatcher.waitForFinished();
}

void CaptureModel::requestStop() {
  m_refreshTimer.stop();
  m_fallbackRefreshTimer.stop();
  m_midnightTimer.stop();
  m_rescanQueued = false;
  m_cancel->store(true);
}

void CaptureModel::scheduleMidnight() {
  const QDateTime now = QDateTime::currentDateTime();
  const QDateTime midnight = now.date().addDays(1).startOfDay();
  m_midnightTimer.start(static_cast<int>(now.msecsTo(midnight)) + 1000);
}

void CaptureModel::checkDayRollover() {
  const QDate today = QDate::currentDate();
  if (today == m_labelDate) {
    return;
  }
  m_labelDate = today;
  m_dayLabelCache.clear();
  m_shortDateLabelCache.clear();
  if (!m_records.isEmpty()) {
    emit dataChanged(index(0), index(static_cast<int>(m_records.size()) - 1),
                     {CaptureRoles::DayLabelRole, CaptureRoles::DateLabelRole});
  }
  emit dayLabelsChanged();
}

QString CaptureModel::formatDayLabel(const QDate& date) const {
  if (!date.isValid()) {
    return {};
  }
  const auto cached = m_dayLabelCache.constFind(date);
  if (cached != m_dayLabelCache.cend()) {
    return cached.value();
  }
  QString label;
  if (date == m_labelDate) {
    label = QStringLiteral("Today");
  } else if (date == m_labelDate.addDays(-1)) {
    label = QStringLiteral("Yesterday");
  } else if (date.year() == m_labelDate.year()) {
    label = QLocale::system().toString(date, QStringLiteral("dddd, d MMMM"));
  } else {
    label = QLocale::system().toString(date, QStringLiteral("d MMMM yyyy"));
  }
  if (m_dayLabelCache.size() >= 4096) {
    m_dayLabelCache.clear();
  }
  m_dayLabelCache.insert(date, label);
  return label;
}

QString CaptureModel::formatShortDateLabel(const QDate& date) const {
  if (!date.isValid() || date == m_labelDate) {
    return {};
  }
  const auto cached = m_shortDateLabelCache.constFind(date);
  if (cached != m_shortDateLabelCache.cend()) {
    return cached.value();
  }
  const QString label = QLocale::system().toString(
      date, date.year() == m_labelDate.year() ? QStringLiteral("d MMM")
                                              : QStringLiteral("d MMM yyyy"));
  if (m_shortDateLabelCache.size() >= 4096) {
    m_shortDateLabelCache.clear();
  }
  m_shortDateLabelCache.insert(date, label);
  return label;
}

QString CaptureModel::formatTimeLabel(const QTime& time) const {
  return QLocale::system().toString(time, QLocale::ShortFormat);
}

QString CaptureModel::formatKindLabel(const CaptureRecord& record) {
  return record.isDocument() ? QStringLiteral("PDF document") : kindLabel(record.kind);
}

QString CaptureModel::formatSizeLabel(qint64 bytes) { return sizeLabel(bytes); }

QString CaptureModel::formatRawFormat(const CaptureRecord& record) { return rawFormatFor(record); }

QList<CaptureScanner::Root> CaptureModel::roots() const {
  const int depth = m_settings ? m_settings->recursionDepth() : 4;

  // Captures land flat where Omarchy writes them, so depth 1 there. The general
  // media roots recurse, because people foreseeably keep photos in subfolders
  // and a library that cannot see them looks broken.
  QList<CaptureScanner::Root> list = {
      {CaptureLocations::screenshots(), 1, CaptureRecord::Picture, CaptureRecord::Video},
      {CaptureLocations::recordings(), 1, CaptureRecord::Picture, CaptureRecord::Video},
      {CaptureLocations::pictures(), depth, CaptureRecord::Picture, CaptureRecord::Video},
      {CaptureLocations::videos(), depth, CaptureRecord::Picture, CaptureRecord::Video},
  };

  if (!m_settings || m_settings->scanDownloads()) {
    // Anything in Downloads is a download whatever its medium, unless a
    // producer name says otherwise.
    list.append(
        {CaptureLocations::downloads(), 1, CaptureRecord::Download, CaptureRecord::Download});
  }

  for (const QString& folder : std::as_const(m_extraRoots)) {
    list.append({folder, depth, CaptureRecord::Picture, CaptureRecord::Video});
  }
  for (const QString& file : std::as_const(m_extraFiles)) {
    list.append({file, 1, CaptureRecord::Picture, CaptureRecord::Video});
  }
  if (m_settings) {
    for (const QString& folder : m_settings->libraryFolders()) {
      list.append({folder, depth, CaptureRecord::Picture, CaptureRecord::Video});
    }
  }
  return list;
}

QStringList CaptureModel::rootPaths() const {
  QStringList paths;
  for (const CaptureScanner::Root& root : roots()) {
    const QFileInfo info(root.path);
    const QString canonical = info.canonicalFilePath();
    const QString path = canonical.isEmpty() ? QDir::cleanPath(info.absoluteFilePath()) : canonical;
    if (!path.isEmpty() && !paths.contains(path)) paths.append(path);
  }
  return paths;
}

QVariantList CaptureModel::automaticFolders() const {
  struct Source {
    QString label;
    QString path;
  };
  QList<Source> sources = {
      {QStringLiteral("Screenshots"), CaptureLocations::screenshots()},
      {QStringLiteral("Screen recordings"), CaptureLocations::recordings()},
      {QStringLiteral("Pictures"), CaptureLocations::pictures()},
      {QStringLiteral("Videos"), CaptureLocations::videos()},
  };
  if (!m_settings || m_settings->scanDownloads()) {
    sources.append({QStringLiteral("Downloads"), CaptureLocations::downloads()});
  }

  QVariantList result;
  QHash<QString, int> rowByPath;
  for (const Source& source : std::as_const(sources)) {
    const QFileInfo info(source.path);
    QString path = info.canonicalFilePath();
    if (path.isEmpty()) {
      path = QDir::cleanPath(info.absoluteFilePath());
    }
    const auto found = rowByPath.constFind(path);
    if (found == rowByPath.cend()) {
      QVariantMap row;
      row.insert(QStringLiteral("label"), source.label);
      row.insert(QStringLiteral("path"), path);
      row.insert(QStringLiteral("available"), info.isDir());
      rowByPath.insert(path, static_cast<int>(result.size()));
      result.append(row);
      continue;
    }
    QVariantMap row = result.at(*found).toMap();
    row.insert(QStringLiteral("label"), row.value(QStringLiteral("label")).toString() +
                                            QStringLiteral(" + ") + source.label);
    result[*found] = row;
  }
  return result;
}

bool CaptureModel::folderAvailable(const QString& path) const { return QFileInfo(path).isDir(); }

void CaptureModel::addExtraFiles(const QStringList& paths) {
  bool changed = false;
  for (const QString& path : paths) {
    const QFileInfo info(path);
    if (info.isFile() && CaptureScanner::isSupported(CaptureScanner::mediaSuffix(path))) {
      const QString canonical = info.canonicalFilePath();
      const QString entry = info.absoluteFilePath();
      if (!canonical.isEmpty() && m_extraFiles.value(canonical) != entry) {
        m_extraFiles.insert(canonical, entry);
        changed = true;
      }
    }
  }
  if (changed) {
    refresh();
  }
}

void CaptureModel::setExtraRoot(const QString& directory) {
  const QString canonical = QFileInfo(directory).canonicalFilePath();
  const QString home = QFileInfo(QDir::homePath()).canonicalFilePath();
  if (canonical.isEmpty() || !QFileInfo(canonical).isDir() || canonical == home ||
      canonical == QDir::rootPath() || m_extraRoots.contains(canonical)) {
    return;
  }
  m_extraRoots.append(canonical);
  rewatch();
  refresh();
}

int CaptureModel::rowCount(const QModelIndex& parent) const {
  return parent.isValid() ? 0 : static_cast<int>(m_records.size());
}

QVariant CaptureModel::data(const QModelIndex& index, int role) const {
  if (!index.isValid() || index.row() < 0 || index.row() >= m_records.size()) {
    return {};
  }

  const CaptureRecord& record = m_records.at(index.row());

  switch (role) {
  case CaptureRoles::PathRole:
    return record.path;
  case CaptureRoles::FileNameRole:
    return record.fileName;
  case CaptureRoles::KindRole:
    return static_cast<int>(record.kind);
  case CaptureRoles::KindLabelRole:
    return formatKindLabel(record);
  case CaptureRoles::CapturedRole:
    return record.captured;
  case CaptureRoles::DayKeyRole:
    return record.captured.date().toString(Qt::ISODate);
  case CaptureRoles::DayLabelRole:
    return formatDayLabel(record.captured.date());
  case CaptureRoles::TimeLabelRole:
    return formatTimeLabel(record.captured.time());
  case CaptureRoles::DateLabelRole:
    return formatShortDateLabel(record.captured.date());
  case CaptureRoles::SizeLabelRole:
    return sizeLabel(record.bytes);
  case CaptureRoles::BytesRole:
    return record.bytes;
  case CaptureRoles::ThumbnailVersionRole:
    return record.thumbnailVersion;
  case CaptureRoles::StampRole:
    return record.modified;
  case CaptureRoles::IsVideoRole:
    return record.isVideo();
  case CaptureRoles::IsDocumentRole:
    return record.isDocument();
  case CaptureRoles::FavoriteRole:
    return record.favorite;
  case CaptureRoles::HiddenRole:
    return record.hidden;
  case CaptureRoles::CameraRole:
    return record.camera;
  case CaptureRoles::LensRole:
    return record.lens;
  case CaptureRoles::RatingRole:
    return record.rating;
  case CaptureRoles::CaptionRole:
    return record.caption;
  case CaptureRoles::RawFormatRole:
    return rawFormatFor(record);
  case CompanionPathRole:
    return record.companionPath;
  default:
    return {};
  }
}

QHash<int, QByteArray> CaptureModel::roleNames() const {
  return {
      {CaptureRoles::PathRole, "path"},
      {CaptureRoles::FileNameRole, "fileName"},
      {CaptureRoles::KindRole, "kind"},
      {CaptureRoles::KindLabelRole, "kindLabel"},
      {CaptureRoles::CapturedRole, "captured"},
      {CaptureRoles::DayKeyRole, "dayKey"},
      {CaptureRoles::DayLabelRole, "dayLabel"},
      {CaptureRoles::TimeLabelRole, "timeLabel"},
      {CaptureRoles::DateLabelRole, "dateLabel"},
      {CaptureRoles::SizeLabelRole, "sizeLabel"},
      {CaptureRoles::BytesRole, "bytes"},
      {CaptureRoles::StampRole, "stamp"},
      {CaptureRoles::ThumbnailVersionRole, "thumbnailVersion"},
      {CaptureRoles::IsVideoRole, "isVideo"},
      {CaptureRoles::IsDocumentRole, "isDocument"},
      {CaptureRoles::FavoriteRole, "favorite"},
      {CaptureRoles::HiddenRole, "hidden"},
      {CaptureRoles::CameraRole, "camera"},
      {CaptureRoles::LensRole, "lens"},
      {CaptureRoles::RatingRole, "rating"},
      {CaptureRoles::CaptionRole, "caption"},
      {CaptureRoles::RawFormatRole, "rawFormat"},
      {CompanionPathRole, "companionPath"},
  };
}

QString CaptureModel::companionPathAt(int row) const {
  return row >= 0 && row < m_records.size() ? m_records.at(row).companionPath : QString();
}

QString CaptureModel::pathAt(int row) const {
  if (row < 0 || row >= m_records.size()) {
    return {};
  }
  return m_records.at(row).path;
}

QString CaptureModel::deletionPathAt(int row) const {
  if (row < 0 || row >= m_records.size()) return {};
  const auto& record = m_records.at(row);
  return record.entryPath.isEmpty() ? record.path : record.entryPath;
}

int CaptureModel::rowOf(const QString& path) const {
  if (m_rowIndexValid) {
    return m_rowsByPath.value(path, -1);
  }
  for (int row = 0; row < m_records.size(); ++row) {
    if (m_records.at(row).path == path) {
      return row;
    }
  }
  return -1;
}

void CaptureModel::setMetadataIndexing(bool indexing) {
  if (m_metadataIndexing == indexing) return;
  m_metadataIndexing = indexing;
  emit metadataIndexingChanged();
}

void CaptureModel::applyMetadata(const QList<MetadataUpdate>& updates) {
  if (updates.isEmpty() || m_records.isEmpty()) {
    return;
  }

  // Each update that still describes the file on disk, by row.
  QList<std::pair<int, const MetadataUpdate*>> pending;
  pending.reserve(updates.size());
  for (const MetadataUpdate& update : updates) {
    const int row = rowOf(update.path);
    if (row < 0) {
      continue;
    }
    const CaptureRecord& record = m_records.at(row);
    if (record.modified != update.modified || record.bytes != update.bytes ||
        record.device != update.device || record.inode != update.inode) {
      continue;
    }
    m_metadata.insert(record.path, update);
    pending.append({row, &update});
  }
  std::sort(pending.begin(), pending.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });

  // Changed rows are applied and announced one run at a time. The proxy
  // re-sorts a run by searching the rows around it, which only works while
  // every other row still holds the date it was sorted by. Changing a whole
  // batch first left the later runs' new dates in their old places, so the
  // earlier runs landed out of order: copies sorted by the day they were
  // made sat above "Yesterday" under their camera date.
  const QList<int> dateRoles {CaptureRoles::CapturedRole, CaptureRoles::DayKeyRole,
                              CaptureRoles::DayLabelRole, CaptureRoles::TimeLabelRole,
                              CaptureRoles::DateLabelRole};
  const QList<int> cameraRoles {CaptureRoles::CameraRole, CaptureRoles::LensRole};
  int first = -1;
  int last = -1;
  bool runDate = false;
  bool runCamera = false;
  const auto announce = [&] {
    if (first < 0) return;
    QList<int> roles;
    if (runDate) roles.append(dateRoles);
    if (runCamera) roles.append(cameraRoles);
    emit dataChanged(index(first), index(last), roles);
    first = last = -1;
    runDate = runCamera = false;
  };
  for (const auto& [row, update] : std::as_const(pending)) {
    CaptureRecord& record = m_records[row];
    const bool date = update->captured.isValid() && !record.hasProducerTimestamp &&
                      record.captured != update->captured;
    const bool camera = record.camera != update->camera || record.lens != update->lens;
    if (!date && !camera) {
      continue;
    }
    if (first >= 0 && row > last + 1) announce();
    if (date) record.captured = update->captured;
    if (camera) {
      record.camera = update->camera;
      record.lens = update->lens;
    }
    if (first < 0) first = row;
    last = row;
    runDate = runDate || date;
    runCamera = runCamera || camera;
  }
  announce();
}

QString CaptureModel::dayLabelAt(int row) const {
  if (row < 0 || row >= m_records.size()) {
    return {};
  }
  return formatDayLabel(m_records.at(row).captured.date());
}

QUrl CaptureModel::fileUrl(const QString& path) const {
  if (CameraRaw::isRawFile(path)) return CameraRaw::previewUrl(path);
  // The preview plays a GIF or WebP with Qt's movie reader, which tries every
  // installed plugin on contents that don't match the name and journals
  // nothing.
  const QString suffix = CaptureScanner::mediaSuffix(path);
  if ((suffix == u"gif" || suffix == u"webp") &&
      (!ImageFormats::looksAnimated(path, suffix) || DecodeJournal::isBlocked(path))) {
    return {};
  }
  return QUrl::fromLocalFile(path);
}

QSize CaptureModel::pictureSize(const QString& path) const {
  if (CameraRaw::isRawFile(path)) {
    return CameraRaw::fullSize(path);
  }
  const ImageBudget::Estimate estimate = ImageBudget::estimate(path);
  return estimate.oriented;
}

void CaptureModel::readPicture(const QString& path) {
  const QUrl source = fileUrl(path);
  // Screens are read here, on the GUI thread.
  const int edge = ImageBudget::reducedEdge();
  QtConcurrent::run([path, source, edge] {
    QVariantMap picture{{QStringLiteral("path"), path}, {QStringLiteral("source"), source}};
    // An extensionless file is identified by its header, so this is read here
    // too. Raws, animations, videos and documents keep their own loading.
    const QString suffix = CaptureScanner::mediaSuffix(path);
    // A .gif or .webp that isn't one is read as a still, pinned, like any
    // other picture under the wrong name; one that crashed Omaroll gets its
    // error below.
    const bool animated = (suffix == u"gif" || suffix == u"webp") &&
                          ImageFormats::looksAnimated(path, suffix) && !DecodeJournal::isBlocked(path);
    if (!CaptureScanner::isImage(suffix) || CameraRaw::isRaw(suffix) || animated) {
      return picture;
    }
    const QString version = FileVersion::key(path);
    const ImageBudget::Estimate estimate = ImageBudget::estimate(path);
    const ImageBudget::Plan plan = ImageBudget::plan(estimate, edge);
    // Nothing Omaroll lists reads it, or it crashed Omaroll before: nothing
    // loads it, and the preview says so.
    if (estimate.unreadable()) {
      picture.insert(QStringLiteral("source"), QUrl());
      picture.insert(QStringLiteral("error"),
                     estimate.blocked ? QStringLiteral("This file crashed Omaroll the last time it "
                                                       "was read")
                                      : plan.error);
      return picture;
    }
    // Another format inside than its name says: read pinned, never guessed.
    if (!plan.reduced && !estimate.direct && estimate.valid()) {
      picture.insert(QStringLiteral("source"), ImageBudget::pinnedUrl(path, version, estimate));
    }
    if (!plan.reduced) return picture;
    // Nothing to load when not even the reduced copy can be decoded.
    // Areas show the detail, so the copy only needs the screen's size.
    const int copyEdge = plan.edge > 0 && !plan.areas ? plan.edge : edge;
    picture.insert(QStringLiteral("source"),
                   plan.error.isEmpty() ? ImageBudget::reducedUrl(path, version, copyEdge) : QUrl());
    picture.insert(QStringLiteral("reduced"), true);
    picture.insert(QStringLiteral("width"), plan.size.width());
    picture.insert(QStringLiteral("height"), plan.size.height());
    if (plan.areas) {
      picture.insert(QStringLiteral("areas"), true);
      picture.insert(QStringLiteral("version"), version);
      return picture;
    }
    if (plan.detail) {
      QUrl detail = QUrl::fromLocalFile(path);
      detail.setQuery(QStringLiteral("omaroll=") + version);
      picture.insert(QStringLiteral("detail"),
                     estimate.direct ? detail : ImageBudget::pinnedUrl(path, version, estimate));
    }
    picture.insert(QStringLiteral("note"), plan.note);
    picture.insert(QStringLiteral("error"), plan.error);
    return picture;
  }).then(this, [this, path](const QVariantMap& picture) { emit pictureRead(path, picture); });
}

QUrl CaptureModel::areaUrl(const QString& path, const QString& version, const QRect& area,
                           const QSize& size) const {
  return ImageBudget::areaUrl(path, version, area, size);
}

void CaptureModel::readRawSize(const QString& path, const QUrl& source) {
  if (!CameraRaw::isRawFile(path) || source != fileUrl(path)) {
    return;
  }
  QtConcurrent::run([path] { return CameraRaw::fullSize(path); })
      .then(this, [this, path, source](const QSize& size) {
        // A replacement must not inherit an earlier file's dimensions.
        if (source == fileUrl(path)) emit rawSizeRead(path, source, size);
      });
}

QString CaptureModel::uriList(const QStringList& paths) const {
  return FileDrag::uriList(paths);
}

void CaptureModel::refresh() {
  if (m_cancel->load()) return;
  if (m_scanning) {
    // Fold repeat requests into one follow-up scan rather than queueing many.
    m_rescanQueued = true;
    return;
  }

  m_scanning = true;
  // This scan reads the current files, so a debounced refresh still waiting
  // would only repeat it.
  m_refreshTimer.stop();
  emit scanningChanged();
  startScan();
}

void CaptureModel::startScan() {
  const QList<CaptureScanner::Root> scanRoots = roots();
  const std::shared_ptr<std::atomic_bool> cancel = m_cancel;

  const auto explicitEntries = m_extraFiles;
  const auto explicitPaths = explicitEntries.values();
  const QSet<QString> explicitSources(explicitPaths.cbegin(), explicitPaths.cend());
  const bool downloadsEnabled = !m_settings || m_settings->scanDownloads();
  m_scanWatcher.setFuture(QtConcurrent::run([scanRoots, cancel, explicitEntries, explicitSources, downloadsEnabled] {
    ScanResult result;
    // Resolve source paths on the scan worker, never from a tree delegate.
    // Explicit files are not folder sources; session directories are.
    const QStringList labels{QStringLiteral("Screenshots"), QStringLiteral("Screen recordings"),
                             QStringLiteral("Pictures"), QStringLiteral("Videos")};
    QHash<QString, int> rowByPath;
    for (qsizetype i = 0; i < scanRoots.size(); ++i) {
      const QString source = scanRoots.at(i).path;
      if (source.isEmpty() || explicitSources.contains(source)) continue;
      const QFileInfo info(source);
      QString path = info.canonicalFilePath();
      if (path.isEmpty()) path = QDir::cleanPath(info.absoluteFilePath());
      const QString label = i < labels.size() ? labels.at(i)
                            : i == 4 && downloadsEnabled ? QStringLiteral("Downloads")
                            : info.fileName();
      const auto found = rowByPath.constFind(path);
      if (found == rowByPath.cend()) {
        rowByPath.insert(path, static_cast<int>(result.folderSources.size()));
        result.folderSources.append(QVariantMap{{QStringLiteral("path"), path},
                                               {QStringLiteral("label"), label}});
      } else if (i < labels.size() || (i == 4 && downloadsEnabled)) {
        // Later fixed roots describe the broader media collection. Additional
        // folders keep the fixed label when their canonical paths overlap.
        QVariantMap row = result.folderSources.at(*found).toMap();
        row[QStringLiteral("label")] = label;
        result.folderSources[*found] = row;
      }
    }
    result.records = CaptureScanner::scan(scanRoots, cancel.get(), &result.directories);
    // Discovery deduplicates resolved media. An explicit open still names the
    // entry the user chose, even when a watched folder found its target first.
    for (auto& record : result.records) {
      const QString entry = explicitEntries.value(record.path);
      if (!entry.isEmpty() && QFileInfo(entry).canonicalFilePath() == record.path) {
        record.entryPath = entry;
        record.fileName = QFileInfo(entry).fileName();
      }
    }
    return result;
  }));
}

void CaptureModel::holdPath(const QString& path) {
  m_heldPaths.insert(path);
  scheduleRefresh();
}

void CaptureModel::releasePath(const QString& path) {
  m_heldPaths.remove(path);
  scheduleRefresh();
}

void CaptureModel::adoptResults(ScanResult result) {
  if (m_folderSources != result.folderSources) {
    m_folderSources = std::move(result.folderSources);
    emit folderSourcesChanged();
  }
  QList<CaptureRecord>& scanned = result.records;
  // Row signals can invoke rowOf while this diff is in progress. Fall back to
  // the live list until every removal and insertion has settled.
  m_rowIndexValid = false;
  if (!m_heldPaths.isEmpty()) {
    scanned.removeIf(
        [this](const CaptureRecord& record) { return m_heldPaths.contains(record.path); });
    for (CaptureRecord& record : scanned) {
      if (m_heldPaths.contains(record.companionPath)) record.companionPath.clear();
    }
  }

  if (m_settings) {
    // Recover external moves, but keep unmatched marks: a missing path may
    // belong to a disconnected volume rather than a deleted file.
    m_settings->reconcileMarks(scanned);
    m_settings->reconcileAlbums(scanned);
    m_settings->reconcileTags(scanned);
    for (CaptureRecord& record : scanned) {
      record.favorite = m_settings->isFavorite(record.path);
      record.hidden = m_settings->isHidden(record.path);
      record.rating = m_settings->rating(record.path);
      record.caption = m_settings->caption(record.path);
    }
  }

  // Keep already-resolved metadata through ordinary watcher rescans. Without
  // this, every new screenshot would briefly put copied photos back on their
  // mtime dates, and drop their cameras, until the cache was applied again.
  QSet<QString> livePaths;
  livePaths.reserve(scanned.size());
  for (CaptureRecord& record : scanned) {
    const auto known = m_metadata.constFind(record.path);
    if (known == m_metadata.cend()) {
      continue;
    }
    if (known->modified != record.modified || known->bytes != record.bytes ||
        known->device != record.device || known->inode != record.inode) {
      continue;
    }
    if (!record.hasProducerTimestamp && known->captured.isValid()) {
      record.captured = known->captured;
    }
    record.camera = known->camera;
    record.lens = known->lens;
    livePaths.insert(record.path);
  }
  for (auto it = m_metadata.begin(); it != m_metadata.end();) {
    if (livePaths.contains(it.key())) {
      ++it;
    } else {
      it = m_metadata.erase(it);
    }
  }

  QHash<QString, int> incoming;
  incoming.reserve(scanned.size());
  for (int row = 0; row < scanned.size(); ++row) {
    incoming.insert(scanned.at(row).path, row);
  }

  int removalRuns = 0;
  bool insideRemoval = false;
  for (const CaptureRecord& record : std::as_const(m_records)) {
    const bool missing = !incoming.contains(record.path);
    if (missing && !insideRemoval) {
      ++removalRuns;
    }
    insideRemoval = missing;
  }

  if (removalRuns > kMaximumIncrementalRemovalRuns) {
    beginResetModel();
    m_records = std::move(scanned);
    endResetModel();
  } else {
    // Remove what vanished, in runs from the bottom so row numbers stay valid.
    int row = static_cast<int>(m_records.size()) - 1;
    while (row >= 0) {
      if (incoming.contains(m_records.at(row).path)) {
        --row;
        continue;
      }
      int first = row;
      while (first > 0 && !incoming.contains(m_records.at(first - 1).path)) {
        --first;
      }
      beginRemoveRows({}, first, row);
      m_records.remove(first, row - first + 1);
      endRemoveRows();
      row = first - 1;
    }

    // Update what stayed. A rewritten file (a recording finalised in place)
    // changes its full version, including replacements with preserved mtime.
    QSet<QString> kept;
    kept.reserve(m_records.size());
    for (int existing = 0; existing < m_records.size(); ++existing) {
      CaptureRecord& record = m_records[existing];
      const CaptureRecord& fresh = scanned.at(incoming.value(record.path));
      kept.insert(record.path);
      if (record.device == fresh.device && record.inode == fresh.inode &&
          record.camera == fresh.camera && record.lens == fresh.lens &&
          record.rating == fresh.rating && record.caption == fresh.caption &&
          record.modified == fresh.modified && record.bytes == fresh.bytes &&
          record.thumbnailVersion == fresh.thumbnailVersion &&
          record.entryPath == fresh.entryPath && record.fileName == fresh.fileName &&
          record.kind == fresh.kind && record.video == fresh.video &&
          record.document == fresh.document && record.animated == fresh.animated &&
          record.raw == fresh.raw && record.companionPath == fresh.companionPath &&
          record.captured == fresh.captured &&
          record.hasProducerTimestamp == fresh.hasProducerTimestamp &&
          record.favorite == fresh.favorite && record.hidden == fresh.hidden &&
          record.sidecarPath == fresh.sidecarPath &&
          record.sidecarModified == fresh.sidecarModified &&
          record.sidecarBytes == fresh.sidecarBytes) {
        continue;
      }
      record = fresh;
      const QModelIndex changed = index(existing);
      emit dataChanged(changed, changed);
    }

    // Insert what is new at the top. The scan delivers newest first, and the
    // proxy orders the whole library anyway.
    QList<CaptureRecord> added;
    for (const CaptureRecord& record : scanned) {
      if (!kept.contains(record.path)) {
        added.append(record);
      }
    }
    if (!added.isEmpty()) {
      beginInsertRows({}, 0, static_cast<int>(added.size()) - 1);
      added.append(m_records);
      m_records = std::move(added);
      endInsertRows();
    }
  }

  rebuildRowIndex();

  // An empty answer to a scan that was already superseded, such as the usual
  // folders before a folder passed on the command line, does not mean the
  // library is empty. Stay scanning and start the follow-up now, so the
  // window never flashes its empty state first. Only once in a row: a watched
  // folder that keeps changing without media goes back to the debounce.
  const bool followUpNow = m_rescanQueued && m_records.isEmpty() && !m_cancel->load()
                           && !m_followedUpEmpty;
  m_followedUpEmpty = followUpNow;
  if (!followUpNow) {
    m_scanning = false;
    StartupTrace::note("scan_applied");
    emit scanningChanged();
  }
  emit countChanged();
  emit automaticFoldersChanged();

  checkDayRollover();
  rewatch(result.directories);

  if (m_rescanQueued) {
    m_rescanQueued = false;
    if (followUpNow) {
      startScan();
    } else {
      scheduleRefresh();
    }
  }
}

#ifdef OMAROLL_TESTING
void CaptureModel::setRecordsForTesting(QList<CaptureRecord> records) {
  beginResetModel();
  m_records = std::move(records);
  // Before the reset ends, so its observers find rows by path in the new list.
  rebuildRowIndex();
  endResetModel();
  emit countChanged();
}
#endif

void CaptureModel::rebuildRowIndex() {
  m_rowsByPath.clear();
  m_rowsByPath.reserve(m_records.size());
  for (int row = 0; row < m_records.size(); ++row) {
    m_rowsByPath.insert(m_records.at(row).path, row);
  }
  m_rowIndexValid = true;
}

void CaptureModel::applyMarks() {
  if (!m_settings || m_records.isEmpty()) {
    return;
  }

  // Changed rows are applied and announced one contiguous run at a time,
  // matching applyMetadata() so a proxy sorted by rating keeps its invariant,
  // and only the roles that actually changed in the run are emitted.
  int first = -1;
  int last = -1;
  bool runFavorite = false;
  bool runHidden = false;
  bool runRating = false;
  bool runCaption = false;
  const auto announce = [&] {
    if (first < 0) {
      return;
    }
    QList<int> roles;
    if (runFavorite) roles.append(CaptureRoles::FavoriteRole);
    if (runHidden) roles.append(CaptureRoles::HiddenRole);
    if (runRating) roles.append(CaptureRoles::RatingRole);
    if (runCaption) roles.append(CaptureRoles::CaptionRole);
    emit dataChanged(index(first, 0), index(last, 0), roles);
    first = last = -1;
    runFavorite = runHidden = runRating = runCaption = false;
  };

  for (qsizetype row = 0; row < m_records.size(); ++row) {
    CaptureRecord& record = m_records[row];
    const bool favorite = m_settings->isFavorite(record.path);
    const bool hidden = m_settings->isHidden(record.path);
    const int rating = m_settings->rating(record.path);
    const QString caption = m_settings->caption(record.path);
    const bool favChanged = favorite != record.favorite;
    const bool hidChanged = hidden != record.hidden;
    const bool ratChanged = rating != record.rating;
    const bool capChanged = caption != record.caption;
    if (!favChanged && !hidChanged && !ratChanged && !capChanged) {
      announce();
      continue;
    }
    record.favorite = favorite;
    record.hidden = hidden;
    record.rating = rating;
    record.caption = caption;
    if (first < 0) {
      first = static_cast<int>(row);
    }
    last = static_cast<int>(row);
    runFavorite = runFavorite || favChanged;
    runHidden = runHidden || hidChanged;
    runRating = runRating || ratChanged;
    runCaption = runCaption || capChanged;
  }
  announce();
}

void CaptureModel::rewatch(const QStringList& scannedDirectories) {
  // QFileSystemWatcher is not recursive. The worker scan returns every
  // directory it visited, so installing watches here performs no second walk
  // on the GUI thread. Keep a generous cap so a pathological tree cannot
  // consume the user's inotify allowance. A missing root is watched through
  // its nearest existing ancestor so creating or mounting it triggers a scan.
  // Trees beyond the cap get a quiet worker rescan once a minute instead.
  constexpr int kMaximumWatches = 4096;
  QStringList wanted;
  QSet<QString> wantedSet;
  bool incomplete = false;
  const auto addWanted = [&](const QString& path) {
    if (path.isEmpty() || wantedSet.contains(path)) {
      return;
    }
    if (wanted.size() >= kMaximumWatches) {
      incomplete = true;
      return;
    }
    wanted.append(path);
    wantedSet.insert(path);
  };

  for (const CaptureScanner::Root& root : roots()) {
    QDir candidate(root.path);
    while (!candidate.exists() && !candidate.isRoot()) {
      if (!candidate.cdUp()) {
        break;
      }
    }
    if (!candidate.exists()) {
      continue;
    }

    const QString path = candidate.canonicalPath();
    addWanted(path);
  }
  QStringList orderedDirectories = scannedDirectories;
  orderedDirectories.sort(Qt::CaseSensitive);
  for (const QString& directory : std::as_const(orderedDirectories)) {
    addWanted(directory);
  }

  const QStringList watched = m_watcher.directories();
  const QSet<QString> current(watched.cbegin(), watched.cend());
  QStringList removed;
  for (const QString& path : current) {
    if (!wantedSet.contains(path)) {
      removed.append(path);
    }
  }
  if (!removed.isEmpty()) {
    m_watcher.removePaths(removed);
  }

  QStringList added;
  for (const QString& path : std::as_const(wanted)) {
    if (!current.contains(path)) {
      added.append(path);
    }
  }
  if (!added.isEmpty() && !m_watcher.addPaths(added).isEmpty()) {
    incomplete = true;
  }

  if (incomplete) {
    if (!m_fallbackRefreshTimer.isActive()) {
      m_fallbackRefreshTimer.start();
    }
  } else {
    m_fallbackRefreshTimer.stop();
  }
}

void CaptureModel::scheduleRefresh() { m_refreshTimer.start(); }
