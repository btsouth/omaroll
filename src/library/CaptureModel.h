#pragma once

#include "library/CaptureRecord.h"
#include "library/CaptureRoles.h"
#include "sources/CaptureScanner.h"

#include <QAbstractListModel>
#include <QDate>
#include <QFileSystemWatcher>
#include <QFutureWatcher>
#include <QHash>
#include <QList>
#include <QRect>
#include <QSet>
#include <QSize>
#include <QTimer>
#include <QUrl>
#include <QVariantList>

#include <atomic>
#include <memory>

class AppSettings;

// The library.
//
// Scanning runs on a worker thread. Once Pictures and Videos recurse, a cold
// scan of a large tree is long enough to drop frames if it happens on the GUI
// thread, and the window has to stay live while it works.
//
// Ordinary scan results are applied as a diff: rows that vanished are removed,
// rows that changed are updated in place, and new files are inserted at the
// top. Highly fragmented mass removals use one bounded reset instead of
// thousands of row operations; the grid preserves its place by path across it.
class CaptureModel final : public QAbstractListModel {
  Q_OBJECT
  Q_PROPERTY(QVariantList folderSources READ folderSources NOTIFY folderSourcesChanged)
  Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
  Q_PROPERTY(bool empty READ empty NOTIFY countChanged)
  Q_PROPERTY(bool scanning READ scanning NOTIFY scanningChanged)
  Q_PROPERTY(QVariantList automaticFolders READ automaticFolders
                 NOTIFY automaticFoldersChanged)

public:
  static constexpr int CompanionPathRole = CaptureRoles::ThumbnailVersionRole + 1;
  explicit CaptureModel(AppSettings* settings, QObject* parent = nullptr);
  ~CaptureModel() override;
  void requestStop();

  [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
  [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
  [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

  [[nodiscard]] bool empty() const { return m_records.isEmpty(); }
  // Where favourites, ratings, captions, albums and tags live. Null in a
  // model made without settings.
  [[nodiscard]] AppSettings* settings() const { return m_settings; }
  [[nodiscard]] bool scanning() const { return m_scanning; }
  // A refresh is waiting out its debounce.
  [[nodiscard]] bool refreshPending() const { return m_refreshTimer.isActive(); }
  [[nodiscard]] QVariantList folderSources() const { return m_folderSources; }
  [[nodiscard]] QVariantList automaticFolders() const;
  Q_INVOKABLE [[nodiscard]] bool folderAvailable(const QString& path) const;
  // The folders (and single files) scanned right now, canonical where they
  // exist. Stats each root, so not for a hot path.
  [[nodiscard]] QStringList rootPaths() const;

  // Direct access for the proxy's sort and filter, which would otherwise pay
  // for a QVariant per role per comparison across the whole library.
  [[nodiscard]] const CaptureRecord& recordAt(int row) const { return m_records.at(row); }
  [[nodiscard]] QString formatDayLabel(const QDate& date) const;
  [[nodiscard]] QString formatShortDateLabel(const QDate& date) const;
  [[nodiscard]] QString formatTimeLabel(const QTime& time) const;
  [[nodiscard]] static QString formatKindLabel(const CaptureRecord& record);
  [[nodiscard]] static QString formatSizeLabel(qint64 bytes);
  [[nodiscard]] static QString formatRawFormat(const CaptureRecord& record);

  struct MetadataUpdate {
    QString path;
    qint64 modified = 0;
    qint64 bytes = 0;
    QDateTime captured;
    quint64 device = 0;
    quint64 inode = 0;
    QString camera;
    QString lens;
  };

  // Replaces mtime fallbacks with dates read from embedded media metadata and
  // records the camera and lens. File identity is checked again here because
  // extraction is asynchronous.
  void applyMetadata(const QList<MetadataUpdate>& updates);
  void setMetadataIndexing(bool indexing);
  [[nodiscard]] bool metadataIndexing() const { return m_metadataIndexing; }

  // A directory handed to omaroll on the command line or by "Open with",
  // scanned alongside the usual roots for this session only.
  void setExtraRoot(const QString& directory);
  Q_INVOKABLE void addExtraFiles(const QStringList& paths);

  Q_INVOKABLE void refresh();

  // A tool omaroll launched is still writing this file. Scans leave it out
  // until it is released, so a transcode's zero-byte output never shows up as
  // a broken library entry mid-write.
  void holdPath(const QString& path);
  void releasePath(const QString& path);

  Q_INVOKABLE QString pathAt(int row) const;
  Q_INVOKABLE QString deletionPathAt(int row) const;
  Q_INVOKABLE QString companionPathAt(int row) const;
  // The source row for a path, -1 when no scan has brought it in yet. The
  // proxy's rowOf answers "visible under the current filters?"; this answers
  // "in the library at all?".
  Q_INVOKABLE int rowOf(const QString& path) const;
  Q_INVOKABLE QString dayLabelAt(int row) const;

  // "Today" and "Yesterday" are relative to the day the labels were built.
  // Called at midnight and whenever the window comes back, since a laptop
  // that slept through midnight fires no timer.
  Q_INVOKABLE void checkDayRollover();

  // For Image.source. Concatenating "file://" onto a path breaks on any name
  // with a '#' or '?' in it; this goes through the proper encoder. A camera
  // raw is shown from its embedded preview instead; see CameraRaw.
  Q_INVOKABLE QUrl fileUrl(const QString& path) const;

  // What a still preview loads, read on a worker and answered by
  // pictureRead(): {path, source}, and for a very large picture also
  // reduced, width and height (its own upright size), detail (its full
  // resolution, when that can be shown), note and error. A very large JPEG
  // has areas and version instead of detail: zoomed in, the part on screen
  // loads from areaUrl(). See ImageBudget.
  Q_INVOKABLE void readPicture(const QString& path);
  // A still's upright size in pixels, read from its header (a camera raw's
  // from its metadata). Invalid when it cannot be read.
  Q_INVOKABLE QSize pictureSize(const QString& path) const;
  Q_INVOKABLE QUrl areaUrl(const QString& path, const QString& version, const QRect& area,
                           const QSize& size) const;

  // A camera raw's own size, upright, which its preview may be smaller than.
  // Read on a worker and answered by rawSizeRead(); nothing for other files.
  Q_INVOKABLE void readRawSize(const QString& path, const QUrl& source);

  // text/uri-list for a drag: one fully encoded file: URL per line, CRLF
  // terminated as RFC 2483 asks, which is what Nautilus, browsers and Electron
  // apps parse on drop.
  Q_INVOKABLE QString uriList(const QStringList& paths) const;

#ifdef OMAROLL_TESTING
  // Replaces the library without a scan, for search and filter tests that
  // need tens of thousands of rows.
  void setRecordsForTesting(QList<CaptureRecord> records);
#endif

signals:
  void metadataIndexingChanged();
  void rawSizeRead(const QString& path, const QUrl& source, QSize size);
  void pictureRead(const QString& path, const QVariantMap& picture);
  void countChanged();
  void scanningChanged();
  void automaticFoldersChanged();
  void folderSourcesChanged();
  // "Today" became "Yesterday": every day label is stale at once.
  void dayLabelsChanged();

private:
  struct ScanResult {
    QList<CaptureRecord> records;
    QStringList directories;
    QVariantList folderSources;
  };

  [[nodiscard]] QList<CaptureScanner::Root> roots() const;
  void rewatch(const QStringList& scannedDirectories = {});
  void startScan();
  void scheduleRefresh();
  void scheduleMidnight();
  void applyMarks();
  void adoptResults(ScanResult result);
  void rebuildRowIndex();

  AppSettings* m_settings = nullptr;
  QStringList m_extraRoots;
  QVariantList m_folderSources;
  QHash<QString, QString> m_extraFiles;
  QSet<QString> m_heldPaths;
  QList<CaptureRecord> m_records;
  QHash<QString, int> m_rowsByPath;
  bool m_rowIndexValid = true;
  QHash<QString, MetadataUpdate> m_metadata;
  QFileSystemWatcher m_watcher;
  QFutureWatcher<ScanResult> m_scanWatcher;
  // Set on teardown so a scan in flight stops walking instead of finishing a
  // large tree nobody will look at.
  std::shared_ptr<std::atomic_bool> m_cancel;
  // omarchy-capture-* writes and the compositor's own churn both arrive as
  // bursts; coalesce so a single screenshot does not trigger several rescans.
  QTimer m_refreshTimer;
  // Used only when a very broad tree exceeds the bounded inotify watch set.
  // The scan itself stays on the worker thread.
  QTimer m_fallbackRefreshTimer;
  QTimer m_midnightTimer;
  QDate m_labelDate;
  mutable QHash<QDate, QString> m_dayLabelCache;
  mutable QHash<QDate, QString> m_shortDateLabelCache;
  bool m_scanning = false;
  bool m_metadataIndexing = false;
  // A scan requested while one is already running, so the newest state is not
  // lost to a rescan that started a moment too early.
  bool m_rescanQueued = false;
  // The last scan came back empty and its follow-up started at once.
  bool m_followedUpEmpty = false;
};
